// SPDX-License-Identifier: GPL-3.0-or-later
//
// recomparch_ps2_test: checks the PlayStation 2 family's groundwork.
//   recomparch_ps2_test
//       the checks that need no files: single instructions and floating point against results recorded on
//       a real console (ee_hardware.inc, fpu_hardware.inc, vu_hardware.inc) and against PCSX2's exact
//       floats (fpu_pcsx2.inc), small programs in the interpreter and on the vector units, the file readers
//       on made-up files, damaged ones included
//   recomparch_ps2_test --program P.elf [--expected P.expected] [--compiled P.so] [--interpreted LIST] [--show]
//       runs a whole test program (ps2autotests) and compares what it prints with what it printed on
//       a real console; with --compiled its code comes from a library made by tools/ps2/ee_translate.py;
//       --interpreted writes where the interpreter had to start, and how often
//   recomparch_ps2_test --module M.irx
//       reads an I/O processor module and says what is in it
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <random>
#include <set>
#include <span>
#include <string>
#if !defined(_WIN32)
#include <dlfcn.h>
#endif

#include "ps2/ee_float4.h"
#include "ps2/gs.h"
#include "random_programs.h"
#include "test_kernel.h"
#include "mips/mips_code.h"
#if __has_include("install/library_consoles.h") // (there once the hub knows consoles whose family is a library)
#include "ps2/ps2_console.h"
#include "ps2_disc.h"
#define HUB_ROW
#endif

using namespace ee;

static int g_checks = 0, g_failed = 0;
void Check(bool ok, const std::string& what)
{
    g_checks++;
    if (!ok && ++g_failed <= 40)
        std::printf("FAILED: %s\n", what.c_str());
}
void TestVectorUnits(); // vu_test.cpp
void TestGraphics();    // gs_test.cpp
gs::Picture FirstPicture();
void TestHardware();    // hw_test.cpp
void TestCards();       // card_test.cpp
void TestIoSide();      // iop_test.cpp
void TestModulesRun();  // module_test.cpp
void TestIpu();         // ipu_test.cpp

namespace
{
std::string Hex(uint64_t v, int digits = 8)
{
    char t[24];
    std::snprintf(t, sizeof t, "%0*llx", digits, (unsigned long long)v);
    return t;
}

// --- floating point: every line of the first table is what a real console printed ---
struct FloatCase
{
    const char* op;
    uint32_t a, b, result;
};
const FloatCase kFloatCases[] = {
#include "fpu_hardware.inc"
};
const FloatCase kHardCases[] = {
#include "fpu_pcsx2.inc"
};
void TestFloatCases(std::span<const FloatCase> cases, const char* source)
{
    for (const FloatCase& c : cases)
    {
        const std::string op = c.op;
        uint32_t v = 0;
        if (op == "add")
            v = FAdd(c.a, c.b).v;
        else if (op == "sub")
            v = FSub(c.a, c.b).v;
        else if (op == "mul")
            v = FMul(c.a, c.b).v;
        else if (op == "div")
            v = FDiv(c.a, c.b).v;
        else if (op == "sqrt")
            v = FSqrt(c.a).v;
        else if (op == "rsqrt")
            v = FRsqrt(c.a, c.b).v;
        else if (op == "cvt.w")
            v = FToInt(c.a);
        else if (op == "cvt.s")
            v = FFromInt(c.a);
        else
            Check(false, "unknown operation " + op);
        Check(v == c.result, op + " " + Hex(c.a) + ", " + Hex(c.b) + ": " + Hex(v) + ", " + source + " gives " + Hex(c.result));
    }
}
void TestFloats()
{
    TestFloatCases(kFloatCases, "the console");
    TestFloatCases(kHardCases, "PCSX2");
    // The shortcut in the multiplication gives what the multiplier's full array gives.
    std::mt19937 rng(20261222);
    int differs = 0, slow = 0, low = 0;
    for (int n = 0; n < 2000000; n++)
    {
        uint32_t a = (rng() & 0x7FFFFF) | 0x800000, b = (rng() & 0x7FFFFF) | 0x800000;
        if (n & 1) // round numbers, as programs like them
            a &= ~0u << (rng() % 24), b &= ~0u << (rng() % 24);
        a |= 0x800000, b |= 0x800000;
        const uint64_t full = (uint64_t)a * b, array = full - ((FBoothLow(a, b) ^ (uint32_t)full) & 0x8000);
        const uint32_t top = full >> 47 ? 24 : 23;
        differs += FMulMantissa(a, b) >> 23 != array >> 23;
        low += array >> top != full >> top;
        slow += (full & 0x7FFFFF) < 0x8000 && (b & 0xFFFF) != 0;
    }
    Check(differs == 0, "the multiplication's shortcut changes " + std::to_string(differs) + " products");
    std::printf("multiplication: %.3f %% of 2,000,000 products one step low, the slow part ran for %.2f %%\n", low / 20000.0,
                slow / 20000.0);
}

// Four at a time (ee_float4.h) against one at a time.
void TestFloats4()
{
    std::mt19937 rng(4);
    auto number = [&]() -> uint32_t {
        const uint32_t x = rng();
        switch (rng() % 8)
        {
        case 0: return x;
        case 1: return x & 0xFF800000;
        case 2: return x & ~0u << (rng() % 24);
        case 3: return (x & 0x807FFFFF) | (rng() % 4) << 23; // the smallest
        case 4: return x | 0x7F000000;                       // the biggest
        case 5: return (x & FSIGN) | FMAX;
        default: return (x & 0x807FFFFF) | (112 + rng() % 30) << 23;
        }
    };
    int differs = 0;
    for (int n = 0; n < 500000; n++)
    {
        U4 a, b, acc, over;
        for (int k = 0; k < 4; k++)
        {
            a[k] = number(), acc[k] = number(), over[k] = rng() % 8 ? 0 : ~0u;
            b[k] = rng() % 6 ? number() : a[k] ^ (rng() % 3) ^ (rng() & FSIGN); // nearly the same: the sum gets short
        }
        const Float4 got[4] = {FAdd4(a, b), FMul4(a, b), FMulAdd4(acc, over, a, b, false), FMulAdd4(acc, over, a, b, true)};
        for (int k = 0; k < 4; k++)
        {
            const FloatResult want[4] = {FAdd(a[k], b[k]), FMul(a[k], b[k]), FMulAdd(acc[k], over[k], a[k], b[k], false),
                                         FMulAdd(acc[k], over[k], a[k], b[k], true)};
            for (int op = 0; op < 4; op++)
                differs += got[op].v[k] != want[op].v || got[op].over[k] != ((want[op].flags & F_OVER) ? ~0u : 0) ||
                           got[op].under[k] != ((want[op].flags & F_UNDER) ? ~0u : 0);
        }
    }
    Check(differs == 0, "four floats at once give " + std::to_string(differs) + " results other than one at a time");
}

// --- single instructions ---
struct Bench
{
    State s{};
    std::vector<uint8_t> ram = std::vector<uint8_t>(RAM_SIZE), scratch = std::vector<uint8_t>(SCRATCH_SIZE);
    int traps = 0;
    Trap last{};
    uint32_t trap_pc = 0;
    Bench()
    {
        s.bus = {ram.data(), scratch.data(), this, nullptr, nullptr};
        s.user = this;
        s.trap = [](State& st, Trap what, uint32_t) {
            Bench& b = *(Bench*)st.user;
            b.traps++, b.last = what, b.trap_pc = st.pc;
        };
        s.limit = INT64_MAX;
    }
    void Put(uint32_t at, std::initializer_list<uint32_t> words)
    {
        for (uint32_t w : words)
            Store<uint32_t>(s, at, w), at += 4;
    }
};
Reg Words(uint32_t w3, uint32_t w2, uint32_t w1, uint32_t w0) { return {.w = {w0, w1, w2, w3}}; }
std::string Show(const Reg& r) { return Hex(r.d[1], 16) + "_" + Hex(r.d[0], 16); }
uint32_t R(uint32_t op, uint32_t rs, uint32_t rt, uint32_t rd, uint32_t sa, uint32_t fn)
{
    return op << 26 | rs << 21 | rt << 16 | rd << 11 | sa << 6 | fn;
}

void TestInstructions()
{
    Bench b;
    State& s = b.s;
    const Reg x = Words(0x0F0E0D0C, 0x0B0A0908, 0x07060504, 0x03020100), y = Words(0x1F1E1D1C, 0x1B1A1918, 0x17161514, 0x13121110);
    s.r[4] = y; // rs
    s.r[5] = x; // rt
    auto is = [&](const char* name, const Reg& want) {
        Check(std::memcmp(&s.r[2], &want, 16) == 0, std::string(name) + ": " + Show(s.r[2]) + ", wanted " + Show(want));
    };
    auto run = [&](uint32_t sub, uint32_t which) { // an instruction of the four multimedia tables
        s.pc = 0x100000;
        const uint32_t w = R(0x1C, 4, 5, 2, which, sub);
        Check(Decode(w) != nullptr, "no instruction " + Hex(w));
        b.Put(0x100000, {w, 0x03E00008, 0});
        InterpretBlock(s);
    };
    run(0x08, 0x1A), is("pextlb", Words(0x17071606, 0x15051404, 0x13031202, 0x11011000));
    run(0x28, 0x1A), is("pextub", Words(0x1F0F1E0E, 0x1D0D1C0C, 0x1B0B1A0A, 0x19091808));
    run(0x08, 0x1B), is("ppacb", Words(0x1E1C1A18, 0x16141210, 0x0E0C0A08, 0x06040200));
    run(0x09, 0x0E), is("pcpyld", Words(0x17161514, 0x13121110, 0x07060504, 0x03020100));
    run(0x29, 0x0E), is("pcpyud", Words(0x0F0E0D0C, 0x0B0A0908, 0x1F1E1D1C, 0x1B1A1918));
    run(0x09, 0x1B), is("prevh", Words(0x09080B0A, 0x0D0C0F0E, 0x01000302, 0x05040706));
    run(0x09, 0x1F), is("prot3w", Words(0x0F0E0D0C, 0x03020100, 0x0B0A0908, 0x07060504));
    s.sa = 5;
    run(0x28, 0x1B), is("qfsrv", Words(0x14131211, 0x100F0E0D, 0x0C0B0A09, 0x08070605));

    // Register 0 stays zero; 32-bit results fill 64 bits with their sign and leave the upper half.
    s.r[2] = Words(1, 2, 3, 4);
    op_addiu(s, 9u << 26 | 2u << 16 | 0xFFFF);
    is("addiu", Words(1, 2, 0xFFFFFFFF, 0xFFFFFFFF));
    op_addiu(s, 9u << 26 | 5);
    Check(s.r[0].d[0] == 0, "register 0 was written");
    // Divisions a PC would stop on
    s.r[4] = Words(0, 0, 0xFFFFFFFF, 0x80000000), s.r[5] = Words(0, 0, 0xFFFFFFFF, 0xFFFFFFFF);
    op_div(s, R(0, 4, 5, 0, 0, 0x1A));
    Check(s.lo.d[0] == 0xFFFFFFFF80000000 && s.hi.d[0] == 0, "-2^31 / -1");
    s.r[5] = {};
    op_div(s, R(0, 4, 5, 0, 0, 0x1A));
    Check(s.lo.d[0] == 1 && s.hi.d[0] == 0xFFFFFFFF80000000, "-2^31 / 0");
    // An addition that doesn't fit traps and leaves the register
    s.r[4].w[0] = 0x7FFFFFFF, s.r[5].w[0] = 1, s.r[2].d[0] = 7;
    b.traps = 0;
    op_add(s, R(0, 4, 5, 2, 0, 0x20));
    Check(b.traps == 1 && b.last == Trap::Overflow && s.r[2].d[0] == 7, "add must trap on overflow");
    // Unaligned pairs at every offset, against plain bytes
    for (uint32_t off = 0; off < 8; off++)
    {
        for (uint32_t k = 0; k < 32; k++)
            b.ram[0x2000 + k] = (uint8_t)(k + 1);
        uint64_t want;
        std::memcpy(&want, &b.ram[0x2000 + off], 8);
        s.r[4].d[0] = 0x2000 + off, s.r[2].d[0] = 0;
        op_ldl(s, 0x1Au << 26 | 4 << 21 | 2 << 16 | 7);
        op_ldr(s, 0x1Bu << 26 | 4 << 21 | 2 << 16 | 0);
        Check(s.r[2].d[0] == want, "ldl/ldr at offset " + std::to_string(off));
        op_lwl(s, 0x22u << 26 | 4 << 21 | 2 << 16 | 3);
        op_lwr(s, 0x26u << 26 | 4 << 21 | 2 << 16 | 0);
        Check(s.r[2].d[0] == Sext((uint32_t)want), "lwl/lwr at offset " + std::to_string(off));
        s.r[2].d[0] = 0x8877665544332211;
        op_sdl(s, 0x2Cu << 26 | 4 << 21 | 2 << 16 | 7);
        op_sdr(s, 0x2Du << 26 | 4 << 21 | 2 << 16 | 0);
        uint64_t got;
        std::memcpy(&got, &b.ram[0x2000 + off], 8);
        const bool around = (off == 0 || b.ram[0x2000 + off - 1] == off) && b.ram[0x2000 + off + 8] == off + 9;
        Check(got == 0x8877665544332211 && around, "sdl/sdr at offset " + std::to_string(off));
    }
    // At the very end of a memory, with every offset an address can have: never past it (the sanitizer
    // build looks), and the low bits of the address don't count.
    for (uint32_t end : {RAM_SIZE, 0x70000000 + SCRATCH_SIZE})
        for (uint32_t back = 1; back <= 16; back++)
        {
            Store<uint64_t>(s, end - back, 0x1122334455667788);
            Store<Reg>(s, end - back, s.r[4]);
            Store<uint32_t>(s, end - back, 0x99AABBCC);
            Store<uint16_t>(s, end - back, 0xDDEE);
            Check(Load<uint16_t>(s, end - back) == 0xDDEE && Load<uint64_t>(s, end - 8) == Load<uint64_t>(s, end - 1),
                  "memory's end, " + std::to_string(back) + " bytes before it");
        }
    for (uint32_t view : {0x00000000u, 0x20000000u, 0x30000000u, 0x80000000u, 0xA0000000u}) // one memory, five addresses
    {
        Store<uint32_t>(s, view + 0x3000, view + 1);
        Check(Load<uint32_t>(s, view + 0x3000) == view + 1 && Load<uint32_t>(s, 0x3000) == view + 1, "RAM seen at " + Hex(view));
    }
    // Branches: the slot always runs, except after a "likely" branch that isn't taken; a link is made
    // either way.
    auto branch = [&](uint32_t word, uint32_t pc, bool slot, const char* what) {
        s.r[2] = {}, s.r[31] = {};
        s.pc = 0x1000;
        b.Put(0x1000, {word, 0x24020001, 0}); // slot: li v0, 1
        InterpretBlock(s);
        Check(s.pc == pc && s.r[2].d[0] == (slot ? 1u : 0u),
              std::string(what) + ": at " + Hex(s.pc) + ", slot " + (s.r[2].d[0] ? "ran" : "skipped"));
    };
    branch(0x10000004, 0x1014, true, "beq taken");
    branch(0x14000004, 0x1008, true, "bne not taken");
    branch(0x50000004, 0x1014, true, "beql taken");
    branch(0x54000004, 0x1008, false, "bnel not taken");
    branch(0x04100004, 0x1008, true, "bltzal not taken");
    Check(s.r[31].d[0] == 0x1008, "bltzal links even when not taken");
    branch(0x0C000500, 0x1400, true, "jal");
    Check(s.r[31].d[0] == 0x1008, "jal links");
}

// What the recorded results (below) don't reach.
void TestMoreInstructions()
{
    Bench b;
    State& s = b.s;
    s.r[4].d[0] = 0x10000, s.r[2] = {}; // (more than 0xFFFF, less than -1 without its sign)
    op_sltiu(s, 0x0Bu << 26 | 4 << 21 | 2 << 16 | 0xFFFF);
    Check(s.r[2].d[0] == 1, "sltiu compares with a number whose sign was extended");
    s.r[5].d[0] = 0x80000000;
    op_srl(s, R(0, 0, 5, 2, 0, 0x02));
    Check(s.r[2].d[0] == 0xFFFFFFFF80000000, "srl by 0 extends the sign");
    s.r[4].d[0] = 0x7FFFFFFF, s.r[5].d[0] = 1;
    op_dadd(s, R(0, 4, 5, 2, 0, 0x2C));
    Check(b.traps == 0 && s.r[2].d[0] == 0x80000000, "dadd of numbers that fit 64 bits");
    s.r[4].d[0] = 0x7FFFFFFFFFFFFFFF;
    op_dadd(s, R(0, 4, 5, 2, 0, 0x2C));
    Check(b.traps == 1 && b.last == Trap::Overflow && s.r[2].d[0] == 0x80000000, "dadd traps when 64 bits don't hold it");
    op_teq(s, R(0, 4, 5, 0, 0, 0x34));
    Check(b.traps == 1, "teq of different numbers");
    s.r[5] = s.r[4];
    op_teq(s, R(0, 4, 5, 0, 0, 0x34));
    Check(b.traps == 2 && b.last == Trap::TrapIf, "teq of equal numbers traps");
    // The scratchpad has 16 KB and repeats.
    Store<uint32_t>(s, 0x70000010, 1), Store<uint32_t>(s, 0x70002010, 2), Store<uint32_t>(s, 0x70004014, 3);
    Check(Load<uint32_t>(s, 0x70000010) == 1 && Load<uint32_t>(s, 0x70004010) == 1 && Load<uint32_t>(s, 0x70000014) == 3,
          "the scratchpad's size");
    // A jump stays in its quarter of a gigabyte; a trap in a delay slot sees where the program goes on.
    b.Put(0x1000, {0x08000500, 0x0000000C, 0}); // j 0x1400; syscall
    s.pc = 0x80001000;
    InterpretBlock(s);
    Check(b.last == Trap::Syscall && b.trap_pc == 0x80001400 && s.pc == 0x80001400, "a system call beside a jump: " + Hex(b.trap_pc));
    s.pc = 0x4000; // nothing but zeros (sll 0, 0, 0) from here on: the caller gets a look at the clock
    Check(InterpretBlock(s) <= 8192, "a long straight run comes back");
    // Floating point: the flags of this calculation and those that stay
    auto real = [&](uint32_t fn, uint32_t fs, uint32_t ft) { // an instruction of the unit: f3 = f1 (fn) f2
        s.f[1] = fs, s.f[2] = ft;
        b.Put(0x100000, {0x46000000u | 2 << 16 | 1 << 11 | 3 << 6 | fn, 0x03E00008, 0});
        s.pc = 0x100000;
        InterpretBlock(s);
        return s.f[3];
    };
    Check(real(0x28, 0xBF800000, 0xC0000000) == 0xBF800000 && real(0x29, 0xBF800000, 0xC0000000) == 0xC0000000, "max.s and min.s of -1 and -2");
    s.fcr31 = 0;
    real(0x02, 0x7F000000, 0x7F000000); // too big
    Check(s.fcr31 == (FCR_O | FCR_SO), "flags of a product that is too big: " + Hex(s.fcr31));
    real(0x02, 0x00800000, 0x00800000); // too small
    Check(s.fcr31 == (FCR_U | FCR_SU | FCR_SO), "flags of a product that is too small: " + Hex(s.fcr31));
    Check(real(0x02, 0x00800000, 0x3F000000) == 0 && (s.fcr31 & FCR_U), "half of the smallest number is 0");
    Check(real(0x01, 0x3F800000, 0x33800000) == 0x3F7FFFFF, "1 - 2^-24: the smaller number still counts");
    real(0x1A, 0x7F000000, 0x7F000000); // the accumulator overflows, and madd knows
    Check(real(0x1C, 0xFF000000, 0x3F800000) == FMAX && (s.fcr31 & FCR_O), "madd after an accumulator that was too big");
    real(0x02, 0x3F800000, 0x3F800000);
    Check(s.fcr31 == (FCR_SU | FCR_SO), "flags that stay: " + Hex(s.fcr31));
    s.fcr31 = 0;
    real(0x16, 0x3F800000, 0xBF800000); // 1 / root of -1
    Check(s.fcr31 == (FCR_I | FCR_SI), "flags of the root of a negative number: " + Hex(s.fcr31));
    s.r[4].d[0] = FCR_O;
    op_ctc1(s, 0x44C00000 | 4 << 16 | 0 << 11);
    Check(s.fcr31 == (FCR_I | FCR_SI), "only control register 31 can be written");
    op_ctc1(s, 0x44C00000 | 4 << 16 | 31 << 11);
    Check(s.fcr31 == FCR_O, "control register 31");
    op_cfc1(s, 0x44400000 | 2 << 16 | 0 << 11);
    Check(s.r[2].d[0] == 0x2E30, "control register 0 names the unit");
    s.fcr31 = 0;
    real(0x03, 0x3F800000, 0); // 1 / 0
    Check(s.fcr31 == (FCR_D | FCR_SD), "flags of a division by zero: " + Hex(s.fcr31));
    s.fcr31 = 0, s.f[2] = 0xBF800000;
    op_sqrt_s(s, 0x46000004 | 2 << 16 | 3 << 6);
    Check(s.f[3] == 0x3F800000 && s.fcr31 == (FCR_I | FCR_SI), "the root of -1 is 1, with a flag");
    auto compare = [&](auto op, uint32_t fs, uint32_t ft) {
        s.f[1] = fs, s.f[2] = ft;
        op(s, 2 << 16 | 1 << 11);
        return (s.fcr31 & FCR_C) != 0;
    };
    Check(compare(op_c_le_s, 0x3F800000, 0x3F800000) && !compare(op_c_lt_s, 0x3F800000, 0x3F800000) &&
              compare(op_c_lt_s, 0xC0000000, 0xBF800000) && compare(op_c_eq_s, 0x00000001, 0x80000000),
          "comparisons: equal ones, two negative ones, numbers too small for the format");
    // jalr leaves its way back in the register it names; a taken branch in a taken branch's slot wins, after
    // one instruction behind both (the console's cpu/ee/branchdelay)
    s.r[4].d[0] = 0x2000, s.r[2] = {}, s.r[31] = {};
    b.Put(0x1000, {R(0, 4, 0, 2, 0, 9), 0});
    s.pc = 0x1000;
    InterpretBlock(s);
    Check(s.pc == 0x2000 && s.r[2].d[0] == 0x1008 && s.r[31].d[0] == 0, "jalr's own link register");
    s.r[2] = {};
    b.Put(0x1000, {0x10000004, 0x10000008, 0x24020001});
    s.pc = 0x1000;
    InterpretBlock(s);
    Check(s.pc == 0x1028 && s.r[2].d[0] == 1, "a branch in a branch's slot: at " + Hex(s.pc));
}

const OpInfo kRows[] = {
#define EE_OP(name, mask, value, flow) {#name, mask, value, Flow::flow},
#include "ps2/ee_isa.inc"
#undef EE_OP
};

// What single instructions gave on a real console (ee_hardware.inc): whole numbers, the multimedia set, loads and
// stores, branches. Registers here: rs is 4, rt is 5 (6 where it is written), rd is 6.
struct Number
{
    uint64_t high, low;
};
struct Result
{
    const char* name;
    uint32_t bits;                       // shift or immediate
    uint16_t rs, rt, rd, hi, lo, sa, mem, offset; // before; numbers by their place in kNumbers
    uint16_t reg, hi2, lo2, sa2, mem2;   // after
};
struct BranchResult
{
    const char* name;
    uint16_t rs, rt;
    bool followed, links, slot;
};
#define EE_NUMBER(...)
#define EE_RESULT(...)
#define EE_BRANCH(...)
const Number kNumbers[] = {
#undef EE_NUMBER
#define EE_NUMBER(high, low) {high, low},
#include "ee_hardware.inc"
#undef EE_NUMBER
#define EE_NUMBER(...)
};
const Result kResults[] = {
#undef EE_RESULT
#define EE_RESULT(name, ...) {#name, __VA_ARGS__},
#include "ee_hardware.inc"
#undef EE_RESULT
#define EE_RESULT(...)
};
const BranchResult kBranches[] = {
#undef EE_BRANCH
#define EE_BRANCH(name, ...) {#name, __VA_ARGS__},
#include "ee_hardware.inc"
#undef EE_BRANCH
#undef EE_RESULT
#undef EE_NUMBER
};
void TestRecordedResults()
{
    std::map<std::string, const OpInfo*> ops;
    for (const OpInfo& row : kRows)
        ops[row.name] = &row;
    auto number = [](uint32_t n) { return Reg{.d = {kNumbers[n].low, kNumbers[n].high}}; };
    auto same = [](const Reg& a, const Reg& b) { return a.d[0] == b.d[0] && a.d[1] == b.d[1]; };
    // The register goes in unless the row fixes those bits (sll's rs, plzcw's rt...).
    auto with = [](const OpInfo& op, uint32_t rs, uint32_t rt, uint32_t rd) {
        uint32_t w = op.value;
        for (const auto& [n, at] : {std::pair{rs, 21}, std::pair{rt, 16}, std::pair{rd, 11}})
            if (!(op.mask >> at & 31))
                w |= n << at;
        return w;
    };
    Bench b;
    State& s = b.s;
    for (const Result& r : kResults)
    {
        const OpInfo& op = *ops.at(r.name);
        const uint32_t main = op.value >> 26;
        const bool special = main == 0 || main == 0x1C, memory = main >= 0x1A && !special;
        const bool store = memory && r.name[0] == 's', writes = special || (main != 1 && !store);
        const uint32_t dest = 6;
        for (bool zero : {false, true}) // the second time into register 0, which must stay 0
        {
            if (zero && !writes)
                continue;
            const uint32_t to = zero ? 0 : dest;
            const uint32_t w = (special ? with(op, 4, 5, to) : with(op, 4, writes ? to : 5, 0)) | r.bits;
            s.r[4] = number(r.rs), s.r[5] = number(r.rt), s.r[6] = number(special ? r.rd : r.rt);
            s.hi = number(r.hi), s.lo = number(r.lo), s.sa = r.sa;
            if (memory)
                s.r[4].d[0] = 0x2010 + r.offset - (uint32_t)SIMM(w), Store<Reg>(s, 0x2010, number(r.mem));
            Store<uint64_t>(s, 0x2008, 0x0123456789ABCDEF), Store<uint64_t>(s, 0x2020, 0x0123456789ABCDEF);
            b.Put(0x100000, {w, 0x03E00008, 0});
            s.pc = 0x100000;
            InterpretBlock(s);
            std::string what = std::string(r.name) + " " + Hex(r.bits, 4) + " of " + Show(number(r.rs)) + ", " + Show(number(r.rt));
            if (memory)
                what = std::string(r.name) + " at offset " + std::to_string(r.offset);
            if (writes && !zero)
                Check(same(s.r[6], number(r.reg)), what + ": " + Show(s.r[6]) + ", the console gives " + Show(number(r.reg)));
            Check(same(s.r[0], {}), what + ": register 0 was written");
            Check(same(s.hi, number(r.hi2)) && same(s.lo, number(r.lo2)) && s.sa == r.sa2, what + ": HI " + Show(s.hi) + ", LO " +
                      Show(s.lo) + ", SA " + std::to_string(s.sa));
            if (memory)
                Check(same(Load<Reg>(s, 0x2010), number(r.mem2)) && Load<uint64_t>(s, 0x2008) == 0x0123456789ABCDEF &&
                          Load<uint64_t>(s, 0x2020) == 0x0123456789ABCDEF,
                      what + ": the memory");
        }
    }
    for (const BranchResult& r : kBranches)
    {
        const OpInfo& op = *ops.at(r.name);
        s.r[4] = number(r.rs), s.r[5] = number(r.rt), s.r[6] = {}, s.r[31] = {};
        b.Put(0x100000, {with(op, 4, 5, 0) | 0x10, 0x24060001, 0}); // over 16 instructions; slot: li a2, 1
        s.pc = 0x100000;
        InterpretBlock(s);
        const bool followed = s.pc == 0x100044, slot = s.r[6].d[0] == 1, links = s.r[31].d[0] == 0x100008;
        Check((followed || s.pc == 0x100008) && followed == r.followed && slot == r.slot && links == r.links,
              std::string(r.name) + " " + Show(s.r[4]) + ", " + Show(s.r[5]) + ": the console " + (r.followed ? "jumps" : "goes on"));
    }
    std::printf("recorded on the console: %zu instructions, %zu branches\n", std::size(kResults), std::size(kBranches));
}

void TestTable()
{
    // No word may be two instructions: rows of one opcode exclude each other.
    std::mt19937 rng(5900);
    for (const OpInfo& a : kRows)
    {
        Check((a.value & ~a.mask) == 0, std::string(a.name) + ": value outside its mask");
        for (const OpInfo& b : kRows)
            if (&a != &b)
                Check(((a.value ^ b.value) & a.mask & b.mask) != 0, std::string(a.name) + " and " + b.name + " overlap");
        const OpInfo* op = Decode((rng() & ~a.mask) | a.value);
        Check(op && std::strcmp(op->name, a.name) == 0, std::string(a.name) + " isn't recognised");
    }
}

// --- the file readers, on files made here ---
struct Blob
{
    std::vector<uint8_t> v;
    void At(size_t at, uint32_t x, int size = 4)
    {
        if (v.size() < at + size)
            v.resize(at + size);
        for (int n = 0; n < size; n++)
            v[at + n] = (uint8_t)(x >> (n * 8));
    }
    void Text(size_t at, const char* s)
    {
        for (; *s; s++)
            At(at++, (uint8_t)*s, 1);
    }
    void Header(uint32_t type, uint32_t entry, uint32_t programs, uint32_t sections, uint32_t section_table)
    {
        At(0, 0x464C457F), At(4, 0x00010101), At(8, 0), At(12, 0);
        At(16, type, 2), At(18, 8, 2), At(20, 1), At(24, entry), At(28, 52), At(32, section_table), At(36, 0);
        At(40, 52, 2), At(42, 32, 2), At(44, programs, 2), At(46, 40, 2), At(48, sections, 2), At(50, 0, 2);
    }
    void Part(int n, uint32_t type, uint32_t offset, uint32_t address, uint32_t in_file, uint32_t in_memory)
    {
        const size_t p = 52 + n * 32;
        At(p, type), At(p + 4, offset), At(p + 8, address), At(p + 12, address), At(p + 16, in_file), At(p + 20, in_memory);
        At(p + 24, 7), At(p + 28, 16);
    }
};
Blob MadeUpModule()
{
    Blob f;
    f.Header(0xFF80, 0x20, 2, 2, 0x300);
    f.Part(0, 0x70000080, 0x80, 0, 26 + 7, 0);
    f.Part(1, 1, 0x100, 0, 0x100, 0x140);
    f.At(0x80, 0xFFFFFFFF), f.At(0x84, 0x20), f.At(0x88, 0x8000), f.At(0x8C, 0xC0), f.At(0x90, 0x40), f.At(0x94, 0x40);
    f.At(0x98, 0x0102, 2), f.Text(0x9A, "madeup"), f.At(0xFF, 0, 1);
    const uint32_t c = 0x100; // the code
    f.At(c + 0x20, 0x3C020001); // lui v0, 1        High; with the Low below: 0x10000 - 0x7F40 = 0x80C0
    f.At(c + 0x24, 0x244280C0); // addiu v0, 0x80C0
    f.At(c + 0x28, 0x0C000010); // jal 0x40
    f.At(c + 0x2C, 0x8C4380C4); // lw v1, 0x80C4(v0) a second Low of the same High
    f.At(c + 0x40, 0x03E00008), f.At(c + 0x44, 0);
    f.At(c + 0x50, 0x41E00000), f.At(c + 0x54, 0), f.At(c + 0x58, 0x0101), f.Text(c + 0x5C, "sysclib");
    f.At(c + 0x64, 0x03E00008), f.At(c + 0x68, 0x2400000C), f.At(c + 0x6C, 0x03E00008), f.At(c + 0x70, 0x2400001E);
    f.At(c + 0x74, 0), f.At(c + 0x78, 0);
    f.At(c + 0x80, 0x41C00000), f.At(c + 0x84, 0), f.At(c + 0x88, 0x0203), f.Text(c + 0x8C, "madeup");
    f.At(c + 0x94, 0x40), f.At(c + 0x98, 0), f.At(c + 0x9C, 0x20), f.At(c + 0xA0, 0);
    f.At(c + 0xFC, 0);
    const uint32_t rel[][2] = {{0x20, 5}, {0x24, 6}, {0x28, 4}, {0x2C, 6}, {0x94, 2}, {0x98, 2}, {0x9C, 2}};
    for (uint32_t n = 0; n < 7; n++)
        f.At(0x200 + n * 8, rel[n][0]), f.At(0x204 + n * 8, rel[n][1]);
    for (uint32_t k = 0; k < 20; k++)
        f.At(0x300 + k * 4, 0);
    f.At(0x328 + 4, 9), f.At(0x328 + 16, 0x200), f.At(0x328 + 20, 7 * 8);
    return f;
}
// A module of `lists` sections that all name one list of `entries` relocations of one kind; code and data are
// `words` long.
Blob ModuleWithLists(uint32_t words, uint32_t lists, uint32_t entries, uint32_t kind)
{
    const uint32_t code = 0x100, list = code + words * 4, sections = list + entries * 8;
    Blob f;
    f.v.resize(sections + lists * 40);
    f.Header(0xFF80, 0, 2, lists, sections);
    f.Part(0, 0x70000080, 0x80, 0, 26, 0);
    f.Part(1, 1, code, 0, words * 4, words * 4);
    for (uint32_t n = 0; n < entries; n++)
        f.At(list + n * 8, n % words * 4), f.At(list + n * 8 + 4, kind);
    for (uint32_t n = 0; n < lists; n++)
        f.At(sections + n * 40 + 4, 9), f.At(sections + n * 40 + 16, list), f.At(sections + n * 40 + 20, entries * 8);
    return f;
}
// Small files that ask for much: refused with a sentence, or read without looking at everything again and again.
void TestGreedyFiles()
{
    std::string error;
    ps2::Module m;
    Check(ps2::ReadModule(ModuleWithLists(64, 1, 64, 2).v, m, error) && m.relocs.size() == 64, "a relocation on every word: " + error);
    Check(!ps2::ReadModule(ModuleWithLists(64, 1, 65, 2).v, m, error) && !error.empty(), "more relocations than words");
    Check(!ps2::ReadModule(ModuleWithLists(64, 2, 33, 2).v, m, error), "more relocations than words, in two lists");
    Check(!ps2::ReadModule(ModuleWithLists(8192, 200, 8192, 2).v, m, error), "200 sections that name one relocation list");
    Check(!ps2::ReadModule(ModuleWithLists(8192, 200, 8192, 0).v, m, error), "200 sections that name one list of nothing");

    // 87,381 lists of functions with nothing in them, 400,000 relocations: half a minute when every list's end
    // is looked up among all relocations, no time when it isn't.
    Blob f = ModuleWithLists((2u << 20) / 4, 1, 400000, 2);
    for (uint32_t n = 0; n < 87381; n++)
        f.At(0x100 + n * 24, 0x41C00000);
    for (uint32_t n = 0; n < 400000; n++) // on the lists' heads, not on the zero that ends them
        f.At(0x100 + (2u << 20) + n * 8, (n / 5 * 6 + n % 5) * 4);
    const auto began = std::chrono::steady_clock::now();
    const bool read = ps2::ReadModule(f.v, m, error);
    const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
    Check(read && m.offers.size() == 87381 && m.offers[0].functions.empty(), "many empty lists of functions: " + error);
    Check(took < 5, "many empty lists of functions took " + std::to_string(took) + " s");

    Blob p; // a program whose 17 parts are all the same 2 MB of the file
    p.v.resize(0x400 + (2u << 20));
    p.Header(2, 0x100000, 17, 0, 0);
    for (int n = 0; n < 17; n++)
        p.Part(n, 1, 0x400, 0x100000, 2u << 20, 2u << 20);
    ps2::Program program;
    Check(!ps2::ReadProgram(p.v, program, error), "a program whose parts together are bigger than the memory");
    p.At(44, 16, 2);
    Check(ps2::ReadProgram(p.v, program, error) && program.segments.size() == 16, "a program that fills the memory: " + error);
}
void TestFiles()
{
    std::string error;
    Blob p;
    p.Header(2, 0x100008, 1, 0, 0);
    p.Part(0, 1, 0x60, 0x100000, 16, 64);
    p.At(0x6C, 0);
    ps2::Program prog;
    Check(ps2::ReadProgram(p.v, prog, error) && prog.entry == 0x100008 && prog.segments.size() == 1 &&
              prog.segments[0].data.size() == 16 && prog.segments[0].memory_size == 64,
          "a small program: " + error);
    for (size_t cut = 0; cut < p.v.size(); cut++)
        Check(!ps2::ReadProgram({p.v.data(), cut}, prog, error) && !error.empty(), "a program cut off at " + std::to_string(cut));
    Blob big = p;
    big.At(52 + 20, 33u << 20);
    Check(!ps2::ReadProgram(big.v, prog, error), "a program bigger than the memory");
    Blob out = p;
    out.At(24, 0x100010);
    Check(!ps2::ReadProgram(out.v, prog, error), "a start address outside the file's bytes");
    out.At(24, 0x100002);
    Check(!ps2::ReadProgram(out.v, prog, error), "a start address between two instructions");
    out = p;
    out.At(52 + 20, 15);
    Check(!ps2::ReadProgram(out.v, prog, error), "a part with more bytes in the file than in memory");

    const Blob f = MadeUpModule();
    ps2::Module m;
    Check(ps2::ReadModule(f.v, m, error), "a small module: " + error);
    Check(m.name == "madeup" && m.version == 0x102 && m.entry == 0x20 && m.bss_size == 0x40 && m.relocs.size() == 7,
          "the module's facts");
    Check(m.relocs[1].target == 0x80C0 && m.relocs[3].target == 0x80C4, "two lower halves of one upper half");
    Check(m.wants.size() == 1 && m.wants[0].name == "sysclib" && m.wants[0].functions.size() == 2 &&
              m.wants[0].functions[1].number == 0x1E && m.wants[0].functions[1].offset == 0x6C,
          "what the module wants");
    Check(m.offers.size() == 1 && m.offers[0].functions.size() == 3 && m.offers[0].functions[1].offset == 0 &&
              m.offers[0].functions[2].offset == 0x20,
          "what the module offers (one function lies at offset 0)");
    const std::vector<uint8_t> at = PlaceModule(m, 0x12340);
    auto word = [&](uint32_t o) { return at[o] | at[o + 1] << 8 | at[o + 2] << 16 | (uint32_t)at[o + 3] << 24; };
    Check(at.size() == 0x140, "the module's size in memory");
    Check(word(0x20) == 0x3C020002 && word(0x24) == 0x2442A400,
          "lui/addiu placed: " + Hex(word(0x20)) + " " + Hex(word(0x24)));
    Check(word(0x2C) == 0x8C43A404, "the second lower half placed: " + Hex(word(0x2C)));
    Check(word(0x28) == (0x0C000000 | 0x12380 >> 2) && word(0x94) == 0x12380 && word(0x98) == 0x12340, "jal and words placed");
    Blob twice = f;
    twice.At(52, 1), twice.At(52 + 4, 0x100), twice.At(52 + 16, 16), twice.At(52 + 20, 16);
    Check(!ps2::ReadModule(twice.v, m, error) && error.find("more than one part") != std::string::npos, "a module with two parts: " + error);
    // Damage: any single byte changed, and any length. Nothing may crash (the sanitizer build looks harder).
    for (size_t n = 0; n < f.v.size(); n++)
        for (uint8_t change : {0x01, 0x80, 0xFF})
        {
            Blob d = f;
            d.v[n] ^= change;
            if (ps2::ReadModule(d.v, m, error))
                PlaceModule(m, 0x1000);
        }
    for (size_t cut = 0; cut < f.v.size(); cut++)
        ps2::ReadModule({f.v.data(), cut}, m, error);
    TestGreedyFiles();

    Blob a; // an archive: RESET (empty), ROMDIR (the directory itself), ONE, TWO
    a.Text(0, "RESET"), a.At(12, 0), a.Text(16, "ROMDIR"), a.At(28, 80), a.Text(32, "ONE"), a.At(44, 5), a.Text(48, "TWO");
    a.At(60, 3), a.At(76, 0), a.Text(80, "11111"), a.Text(96, "222");
    std::vector<ps2::ArchiveFile> files;
    Check(ps2::ReadModuleArchive(a.v, files, error) && files.size() == 4 && files[2].name == "ONE" && files[2].data[4] == '1' &&
              files[3].data.size() == 3 && files[3].data[0] == '2',
          "an archive of modules: " + error);
    for (size_t cut = 0; cut < a.v.size(); cut++)
        Check(!ps2::ReadModuleArchive({a.v.data(), cut}, files, error), "an archive cut off at " + std::to_string(cut));

    ps2::BootInfo i = ps2::ReadSystemCnf("BOOT2 = cdrom0:\\ABCD_123.45;1\r\nVER = 1.01\r\nVMODE = NTSC\r\n");
    Check(i.kind == ps2::DiscKind::Ps2 && i.path == "ABCD_123.45" && i.game_id == "ABCD-12345" && i.version == "1.01" &&
              i.video == "NTSC",
          "SYSTEM.CNF of a PS2 disc");
    i = ps2::ReadSystemCnf("BOOT=cdrom:\\DIR\\abcd_123.45;1 args\nTCB = 4\n");
    Check(i.kind == ps2::DiscKind::Ps1 && i.path == "DIR/ABCD_123.45" && i.game_id == "ABCD-12345", "SYSTEM.CNF of a PS1 disc");
    i = ps2::ReadSystemCnf("boot2=cdrom0:\\MAIN.ELF;1");
    Check(i.kind == ps2::DiscKind::Ps2 && i.path == "MAIN.ELF" && i.game_id.empty(), "a program without a serial number");
    Check(ps2::ReadSystemCnf("nothing here").kind == ps2::DiscKind::Unknown, "a SYSTEM.CNF without a program");
}

// --- whole programs ---
bool ReadFile(const std::string& path, std::vector<uint8_t>& out)
{
    std::ifstream f(path, std::ios::binary);
    out.assign(std::istreambuf_iterator<char>(f), {});
    if (!f.is_open())
        std::printf("can't open %s\n", path.c_str());
    return f.is_open();
}
std::vector<std::string> Lines(const std::string& text)
{
    std::vector<std::string> v(1);
    for (char c : text)
        if (c == '\n')
            v.emplace_back();
        else if (c != '\r')
            v.back() += c;
    while (!v.empty() && v.back().empty())
        v.pop_back();
    return v;
}
bool WritePicture(const std::string& path, const gs::Picture& p) // as PPM
{
    std::ofstream out(path, std::ios::binary);
    out << "P6 " << p.width << ' ' << p.height << " 255\n";
    for (const uint32_t v : p.pixels)
        out.put((char)v).put((char)(v >> 8)).put((char)(v >> 16));
    return (bool)out;
}
struct Outside // what hangs on the I/O processor
{
    std::string folder, cards[2], press, sound; // sound: a WAV file for what the sound chip puts out
};
// The sound as a WAV file: 48 kHz, 16 bits, stereo.
bool WriteSound(const std::string& path, const std::vector<int16_t>& pairs)
{
    std::ofstream out(path, std::ios::binary);
    auto put = [&](uint32_t v, int bytes) { out.write((const char*)&v, bytes); }; // (little-endian machines only, as everywhere here)
    const uint32_t data = (uint32_t)(pairs.size() * 2);
    out.write("RIFF", 4), put(36 + data, 4), out.write("WAVEfmt ", 8), put(16, 4), put(1, 2), put(2, 2), put(48000, 4), put(48000 * 4, 4), put(4, 2), put(16, 2);
    out.write("data", 4), put(data, 4), out.write((const char*)pairs.data(), (std::streamsize)data);
    return (bool)out;
}
// "30:4000,35:0,40:8000": from half picture 30 on the buttons 4000 are pressed, and so on (iop::Button, hexadecimal).
uint16_t Pressed(const std::string& press, uint64_t now)
{
    uint16_t v = 0;
    for (const char* p = press.c_str(); *p;)
    {
        char* end;
        const uint64_t at = std::strtoull(p, &end, 10);
        const uint16_t buttons = *end == ':' ? (uint16_t)std::strtoul(end + 1, &end, 16) : (uint16_t)0;
        if (at <= now)
            v = buttons;
        p = *end == ',' ? end + 1 : end + std::strlen(end);
    }
    return v;
}
// review #147, 2: the test kernel answers every interrupt that waits before compiled code gets its next slice (up to 100,000 cycles).
// A program of words put together here installs two handlers, VIF1's interrupt and the end of channel 1, which come a few cycles
// apart, and then waits in a loop that counts as compiled code (a function of this file that only lets the time pass). Each handler
// notes the time it was called. Before the fix the second one was called a whole slice after the first.
namespace two_interrupts
{
constexpr uint32_t A0 = 4, A1 = 5, A2 = 6, A3 = 7, V0 = 2, V1 = 3, T0 = 8, T1 = 9, RA = 31;
constexpr uint32_t Lui(uint32_t rt, uint32_t v) { return 0x3C000000 | rt << 16 | v; }
constexpr uint32_t Ori(uint32_t rt, uint32_t rs, uint32_t v) { return 0x34000000 | rs << 21 | rt << 16 | v; }
constexpr uint32_t Li(uint32_t rt, uint32_t v) { return 0x24000000 | rt << 16 | v; } // addiu rt, zero, v
constexpr uint32_t Addiu(uint32_t rt, uint32_t rs, uint32_t v) { return 0x24000000 | rs << 21 | rt << 16 | v; }
constexpr uint32_t Sw(uint32_t rt, uint32_t offset, uint32_t rs) { return 0xAC000000 | rs << 21 | rt << 16 | offset; }
constexpr uint32_t Lw(uint32_t rt, uint32_t offset, uint32_t rs) { return 0x8C000000 | rs << 21 | rt << 16 | offset; }
constexpr uint32_t J(uint32_t to) { return 0x08000000 | (to >> 2 & 0x3FFFFFF); }
constexpr uint32_t SYSCALL = 0x0000000C, JR_RA = RA << 21 | 8, LOOP = 0x100100, NOTES = 0x200000, END = 0x80000200; // (END: runtime/ps2/system.cpp's END_PC)
void WaitInLoop(ee::State* s) // the compiled "loop": time passes until both handlers have run, then the program ends
{
    uint32_t count;
    std::memcpy(&count, s->bus.ram + NOTES + 8, 4);
    if (count >= 2)
        s->pc = END;
    else
        s->cycles = std::max(s->cycles, s->limit);
}
void TestAnswersEveryInterrupt()
{
    std::vector<uint32_t> code(0xC0, 0);
    const uint32_t main_part[] = {
        Lui(T0, 0x1000), Li(T1, 0x80), Sw(T1, 0x10, T0),                                                  // timer 0 counts the bus clock
        Li(V1, 16), Li(A0, hw::I_VIF1), Lui(A1, 0x10), Ori(A1, A1, 0x200), Li(A2, 0), Li(A3, 0), SYSCALL, // AddIntcHandler(VIF1, at 0x100200)
        Li(V1, 20), Li(A0, hw::I_VIF1), SYSCALL,                                                           // EnableIntc
        Li(V1, 18), Li(A0, hw::VIF1), Lui(A1, 0x10), Ori(A1, A1, 0x280), Li(A2, 0), Li(A3, 0), SYSCALL,    // AddDmacHandler(1, at 0x100280)
        Li(V1, 22), Li(A0, hw::VIF1), SYSCALL,                                                             // EnableDmac
        Lui(T0, 0x1000), Ori(T0, T0, 0x9000), Lui(T1, 0x18), Sw(T1, 0x10, T0), Li(T1, 1), Sw(T1, 0x20, T0), Li(T1, 0x101), Sw(T1, 0, T0), // VIF1: 1 group at 0x180000
        J(LOOP), 0};
    std::copy(std::begin(main_part), std::end(main_part), code.begin());
    code[0x40] = J(LOOP); // 0x100100
    for (uint32_t which = 0; which < 2; which++) // 0x100200 and 0x100280: note timer 0 (the bus clock, started above) and count
    {
        const uint32_t handler[] = {Lui(T0, 0x1000), Lw(T1, 0, T0), Lui(T0, NOTES >> 16), Sw(T1, which * 4, T0), Lw(T1, 8, T0), Addiu(T1, T1, 1), Sw(T1, 8, T0), Li(V0, 0), JR_RA, 0};
        std::copy(std::begin(handler), std::end(handler), code.begin() + 0x80 + which * 0x20);
    }
    ps2::Program program;
    program.entry = 0x100000;
    ps2::Segment text, stream;
    text.address = 0x100000, text.executable = true;
    std::vector<uint8_t> text_bytes(code.size() * 4), stream_bytes = {0x01, 0x00, 0x00, 0x87}; // MARK 1 that tells the processor
    std::memcpy(text_bytes.data(), code.data(), text_bytes.size());
    stream_bytes.resize(16);
    text.data = text_bytes, text.memory_size = (uint32_t)text_bytes.size();
    stream.address = 0x180000, stream.data = stream_bytes, stream.memory_size = 16;
    program.segments = {text, stream};
    // The loop as one compiled function, made from its 8 bytes.
    static uint32_t base, number;
    static const MipsRange range[] = {{LOOP, LOOP + 8, 0}};
    static const MipsEntry entry[] = {{LOOP, 0}};
    static MipsFuncInfo func[1];
    func[0] = {WaitInLoop, mips_hash_words(2166136261u, (const uint8_t*)&code[0x40], 8), 0, 1};
    MipsPiece piece{};
    piece.name = "loop", piece.base = &base, piece.funcs = func, piece.ranges = range, piece.sorted = range, piece.entries = entry;
    piece.func_count = piece.range_count = piece.entry_count = 1, piece.number = &number;
    TestMachine machine;
    const bool ran = machine.Run(program, &piece, 50000000);
    Check(ran, "two interrupts and a compiled loop: " + machine.problem);
    const uint64_t vif = machine.Peek32(NOTES), dma = machine.Peek32(NOTES + 4);
    Check(machine.Peek32(NOTES + 8) == 2 && vif && dma && (vif > dma ? vif - dma : dma - vif) < 1000,
          "both handlers are called at once: at " + std::to_string(vif) + " and " + std::to_string(dma));
}
// The program runs a game picture by picture (System::RunPicture), the tests in one go: both must be the same to the cycle. A program that
// waits ten times for a semaphore its handler of the picture's pause signals, adds up timer 0 each time, and ends; and one nobody wakes.
void TestInSteps()
{
    constexpr uint32_t T2 = 10, START = 0x100000, HANDLER = 0x100200, SEMA = 0x40, COUNT = 0x44, SUM = 0x48, INSIDE = 0x4C, OUTSIDE = 0x50;
    constexpr uint32_t STATUS_TO_T1 = 0x40000000 | T1 << 16 | 12 << 11; // mfc0 t1, Status
    const auto addu = [](uint32_t rd, uint32_t rs, uint32_t rt) { return rs << 21 | rt << 16 | rd << 11 | 0x21; };
    for (const bool woken : {true, false})
    {
        std::vector<uint32_t> code = {
            Lui(T0, 0x1000), Li(T1, 0x80), Sw(T1, 0x10, T0),                                                        // timer 0 counts the bus clock
            Li(V1, 64), Lui(A0, 0x18), SYSCALL, Lui(T0, NOTES >> 16), Sw(V0, SEMA, T0),                             // CreateSema
            Li(V1, 16), Li(A0, hw::I_VBLANK), Lui(A1, 0x10), Ori(A1, A1, 0x200), Li(A2, 0), Li(A3, 0), SYSCALL,      // AddIntcHandler
            Li(V1, woken ? 20 : 47), Li(A0, hw::I_VBLANK), SYSCALL};                                                // EnableIntc, or something harmless
        const size_t again = code.size();
        for (const uint32_t w : {Li(V1, 68), Lui(T0, NOTES >> 16), Lw(A0, SEMA, T0), SYSCALL, STATUS_TO_T1, Lui(T0, NOTES >> 16), Sw(T1, OUTSIDE, T0), Lui(T0, 0x1000), Lw(T1, 0, T0), Lui(T0, NOTES >> 16), // WaitSema
                                 Lw(T2, SUM, T0), addu(T2, T2, T1), Sw(T2, SUM, T0), Lw(T2, COUNT, T0), Addiu(T2, T2, 1), Sw(T2, COUNT, T0), Li(T1, 10)})
            code.push_back(w);
        code.push_back(0x14000000 | T2 << 21 | T1 << 16 | ((uint32_t)(again - code.size() - 1) & 0xFFFF)); // bne t2, t1, again
        for (const uint32_t w : {0u, Li(V1, 4), SYSCALL}) // Exit
            code.push_back(w);
        code.resize((HANDLER - START) / 4);
        for (const uint32_t w : {Li(V1, 0xFFBD), Lui(T0, NOTES >> 16), STATUS_TO_T1, Sw(T1, INSIDE, T0), Lw(A0, SEMA, T0), SYSCALL, Li(V0, 0), JR_RA, 0u}) // iSignalSema
            code.push_back(w);
        std::vector<uint8_t> text_bytes(code.size() * 4), sema_bytes(24, 0);
        std::memcpy(text_bytes.data(), code.data(), text_bytes.size());
        sema_bytes[4] = 1; // at most one, none at the start
        ps2::Segment text, sema;
        text.address = START, text.data = text_bytes, text.memory_size = (uint32_t)text_bytes.size(), text.executable = true;
        sema.address = 0x180000, sema.data = sema_bytes, sema.memory_size = 24;
        ps2::Program program;
        program.entry = START, program.segments = {text, sema};
        TestMachine whole, steps;
        const bool ran = whole.Run(program, nullptr, 100000000);
        int pictures = 0;
        bool goes_on = steps.Load(program, nullptr, 0);
        while (goes_on && pictures < 100)
        {
            const uint64_t before = steps.Hardware().pictures;
            goes_on = steps.RunPicture();
            pictures++;
            Check(steps.Hardware().pictures == before + (goes_on ? 1 : 0), "one half picture at a time");
        }
        const std::string is = whole.problem + "/" + steps.problem + ", " + std::to_string(pictures) + " pictures, " + std::to_string(whole.instructions) + "/" + std::to_string(steps.instructions);
        if (woken)
        {
            Check(ran && steps.problem.empty() && pictures == 11 && whole.Peek32(NOTES + COUNT) == 10, "ten pictures waited for, then the end: " + is);
            // Status tells the two apart (its bits IE and EIE): the library in bought games refuses to start a thread when it seems to be in a handler.
            Check((whole.Peek32(NOTES + OUTSIDE) & 0x10001) == 0x10001 && (whole.Peek32(NOTES + INSIDE) & 1) == 0, "interrupts are on outside a handler and off inside: " + std::to_string(whole.Peek32(NOTES + OUTSIDE)) + "/" + std::to_string(whole.Peek32(NOTES + INSIDE)));
        }
        else
            Check(!ran && whole.problem == steps.problem && whole.problem.find("nothing is left that could wake one") != std::string::npos && pictures == 1,
                  "a program nobody can wake says so: " + is);
        Check(whole.instructions == steps.instructions && whole.Peek32(NOTES + SUM) == steps.Peek32(NOTES + SUM) && whole.Peek32(NOTES + COUNT) == steps.Peek32(NOTES + COUNT),
              "in steps as in one go: " + is);
    }
}
// A program that waits asks the same register over and over, and System::ReadHardware answers it from memory while nothing can have changed. A
// program here asks around everything that does change one: time, a write, a system call, an interrupt that is answered, a transfer, vector
// unit 1. How often it had to ask is what the same program counted when every read still went to the hardware.
void TestAsksAgain()
{
    constexpr uint32_t ASKED[4] = {901395, 1, 404, 9}; // for the picture's pause, the answered interrupt, the transfer, FINISH
    constexpr uint32_t S0 = 16, S1 = 17, S2 = 18, S3 = 19, S4 = 20, T2 = 10, START = 0x100000;
    const auto andi = [](uint32_t rt, uint32_t rs, uint32_t v) { return 0x30000000 | rs << 21 | rt << 16 | v; };
    std::vector<uint32_t> code;
    const auto add = [&](std::initializer_list<uint32_t> words) { code.insert(code.end(), words); };
    const auto call = [&](uint32_t number, uint32_t a0) { add({Li(V1, number), Li(A0, a0), SYSCALL}); };
    // Asks until the bits are there (or gone), and notes how often.
    const auto ask = [&](uint32_t offset, uint32_t base, uint32_t bits, bool there, uint32_t note) {
        add({Li(T2, 0), Lw(T1, offset, base), Addiu(T2, T2, 1), andi(T1, T1, bits), (there ? 0x10000000u : 0x14000000u) | T1 << 21 | 0xFFFC, 0, Sw(T2, note * 4, S0)});
    };
    add({Lui(S0, NOTES >> 16), Lui(S1, 0x1200), Ori(S1, S1, 0x1000), Lui(S2, 0x1000), Ori(S2, S2, 0xE000), Ori(S3, S2, 0x1000), Lui(S4, 0x1000), Ori(S4, S4, 0xD400)});
    ask(0, S1, 8, true, 0);                                                                                              // CSR: the picture's pause
    add({Lw(T1, 0, S1), andi(T1, T1, 8), Sw(T1, 4, S0), Li(T1, 8), Sw(T1, 0, S1), Lw(T1, 0, S1), andi(T1, T1, 8), Sw(T1, 8, S0)}); // a one clears it
    add({Lw(T1, 0x10, S2), Sw(T1, 12, S0), Lui(T1, 0x20), Sw(T1, 0x10, S2), Lw(T1, 0x10, S2), Sw(T1, 16, S0)});          // D_STAT: a mask is turned round
    call(22, 4), add({Lw(T1, 0x10, S2), Sw(T1, 20, S0)});                                                                // EnableDmac
    call(23, 4), add({Lw(T1, 0x10, S2), Sw(T1, 24, S0)});                                                                // DisableDmac
    add({Lw(T1, 0, S3), andi(T1, T1, 4), Sw(T1, 28, S0)}), call(20, 2), ask(0, S3, 4, false, 8);                         // I_STAT: EnableIntc, and it is answered
    add({Lui(T1, 0x18), Sw(T1, 0x10, S4), Li(T1, 0x400), Sw(T1, 0x20, S4), Sw(0, 0x80, S4), Li(T1, 0x100), Sw(T1, 0, S4)}); // 16 KB into the fast memory
    ask(0, S4, 0x100, false, 9);
    add({Lw(T1, 0, S1), 0xDC000000 | S1 << 21 | T2 << 16, 0x3E | T2 << 16 | A1 << 11, Sw(T1, 40, S0), Sw(T2, 44, S0), Sw(A1, 48, S0)}); // CSR in 4 bytes, then in 8 (ld)
    add({Lui(T0, 0x1100), Ori(T0, T0, 0x8000)}); // vector unit 1: 40 steps of nothing, then it sends a list that ends with FINISH
    for (uint32_t n = 0; n < 42; n++)
    {
        const uint32_t lower = n == 40 ? 0x800006FC : 0x8000033C, upper = 0x2FF | (n == 40 ? 0x40000000 : 0);
        for (const auto& [at, w] : {std::pair{n * 8, lower}, std::pair{n * 8 + 4, upper}})
            add({Lui(T1, w >> 16), Ori(T1, T1, w & 0xFFFF), Sw(T1, at, T0)});
    }
    add({Ori(T0, T0, 0x4000), Li(T1, 0), Ori(T1, T1, 0x8001), Sw(T1, 0, T0), Lui(T1, 0x1000), Sw(T1, 4, T0), Li(T1, 0xE), Sw(T1, 8, T0), Sw(0, 12, T0), Sw(0, 16, T0),
         Sw(0, 20, T0), Li(T1, 0x61), Sw(T1, 24, T0), Sw(0, 28, T0)});
    add({Li(T1, 2), Sw(T1, 0, S1), Lw(T1, 0, S1), andi(T1, T1, 2), Sw(T1, 52, S0), 0x48C00000 | 31 << 11}); // ctc2 zero, CMSAR1: from its first step on
    ask(0, S1, 2, true, 14);
    add({Lui(T0, 0x1000), Li(T1, 0x80), Sw(T1, 0x810, T0), Lw(T1, 0x800, T0), 0, 0, 0, 0, Lw(T2, 0x800, T0), Sw(T1, 60, S0), Sw(T2, 64, S0)}); // timer 1 goes on
    add({Li(V1, 4), SYSCALL}); // Exit
    std::vector<uint8_t> bytes(code.size() * 4);
    std::memcpy(bytes.data(), code.data(), bytes.size());
    ps2::Segment text;
    text.address = START, text.data = bytes, text.memory_size = (uint32_t)bytes.size(), text.executable = true;
    ps2::Program program;
    program.entry = START, program.segments = {text};
    TestMachine machine;
    Check(machine.Run(program, nullptr, 100000000), "asking again: " + machine.problem);
    std::string got;
    uint32_t note[17];
    for (uint32_t n = 0; n < 17; n++)
        note[n] = machine.Peek32(NOTES + n * 4), got += " " + std::to_string(note[n]);
    Check(note[1] == 8 && note[2] == 0, "asking again: what a write cleared is gone:" + got);
    Check((note[3] ^ note[4]) == 0x200000 && note[5] == (note[4] | 0x100000) && note[6] == note[4], "asking again: D_STAT after a write and two system calls:" + got);
    Check(note[7] == 4, "asking again: an interrupt waits:" + got);
    Check(note[10] == note[11] && note[12] == 0, "asking again: the same register in 4 and in 8 bytes:" + got);
    Check(note[13] == 0 && note[16] > note[15], "asking again: FINISH wasn't there before, a timer goes on:" + got);
    Check(note[0] == ASKED[0] && note[8] == ASKED[1] && note[9] == ASKED[2] && note[14] == ASKED[3], "asking again: as often as without a shortcut:" + got);
}
// What a broken or hostile program could do to us: calls inside calls without end, things without number, an interrupt handler that never comes back.
void TestLimits()
{
    constexpr uint32_t START = 0x100000, OWN = 0x100200, S0 = 16, S1 = 17, T3 = 11, BLOCK = 0x180000;
    const auto run = [&](std::vector<uint32_t> code, std::vector<uint32_t> own, TestMachine& machine, uint64_t most) {
        code.resize((OWN - START) / 4);
        code.insert(code.end(), own.begin(), own.end());
        std::vector<uint8_t> bytes(code.size() * 4), block(256, 0);
        std::memcpy(bytes.data(), code.data(), bytes.size());
        block[4] = 1, block[20] = 5; // a semaphore that counts to 1; a thread of priority 5
        const uint32_t search[] = {64, 0, 0x80000009, 0, 1, 2, 9, 0xC1, 0x77}, send[] = {BLOCK + 64, iop::Side::PACKETS, 64, 4}; // a packet for the I/O side, and the order to send it
        std::memcpy(&block[64], search, sizeof search), std::memcpy(&block[128], send, sizeof send);
        ps2::Segment text, data;
        text.address = START, text.data = bytes, text.memory_size = (uint32_t)bytes.size(), text.executable = true;
        data.address = BLOCK, data.data = block, data.memory_size = (uint32_t)block.size();
        ps2::Program program;
        program.entry = START, program.segments = {text, data};
        return machine.Run(program, nullptr, most);
    };
    const uint32_t own_address[] = {Lui(A1, OWN >> 16), Ori(A1, A1, OWN & 0xFFFF)};
    {   // system call 80 is the program's own, and makes system call 80
        TestMachine m;
        const bool ran = run({Li(A0, 80), own_address[0], own_address[1], Li(V1, 116), SYSCALL, Li(V1, 80), SYSCALL}, {Li(V1, 80), SYSCALL, JR_RA, 0}, m, 1000000);
        Check(!ran && m.problem.find("without end") != std::string::npos, "limits: calls inside calls: " + m.problem);
    }
    for (const uint32_t call : {32u, 64u, 16u, 18u}) // CreateThread, CreateSema, AddIntcHandler, AddDmacHandler, until one refuses
    {
        // s0: how many worked; then number 7 is given back, and the next one works again
        const uint32_t undo = call == 32 ? 33 : call == 64 ? 65 : call == 16 ? 17 : 19;
        const std::vector<uint32_t> code = {
            Li(S0, 0), Li(S1, 0), Lui(A0, BLOCK >> 16), Lui(A1, 0x10), Li(A2, 0), Li(A3, 0), Li(V1, call), SYSCALL,
            0x04400000 | V0 << 21 | 3, 0, 0x10000000 | 0xFFF7, Addiu(S0, S0, 1),                                                          // bltz v0, on; b again
            Li(A0, 7), Lui(T3, BLOCK >> 16), call < 32 ? 0x00000025 | T3 << 21 | A0 << 11 : 0, Li(A1, 7), Li(V1, undo), SYSCALL,         // Delete(7), Remove(cause, 7)
            Lui(A0, BLOCK >> 16), Lui(A1, 0x10), Li(A2, 0), Li(V1, call), SYSCALL, Lui(T0, NOTES >> 16), Sw(S0, 0, T0), Sw(V0, 4, T0), Li(V1, 4), SYSCALL};
        TestMachine m;
        const bool ran = run(code, {}, m, 1000000);
        const int32_t many = (int32_t)m.Peek32(NOTES), next = (int32_t)m.Peek32(NOTES + 4);
        Check(ran && many >= 254 && many <= 256 && next > 0, "limits: call " + std::to_string(call) + " works " + std::to_string(many) + " times, then again: " + std::to_string(next) + " " + m.problem);
    }
    {   // a transfer list as long as a number goes
        TestMachine m;
        Check(run({Lui(A0, BLOCK >> 16), Li(A1, 0xFFFF), Li(V1, 119), SYSCALL, Lui(T0, NOTES >> 16), Sw(V0, 0, T0), Li(V1, 4), SYSCALL}, {}, m, 1000000) && m.Peek32(NOTES) == 0,
              "limits: too many transfers at once are refused: " + m.problem);
    }
    {   // SifGetReg for 4096 numbers, from 0x100 on: asking doesn't take the room of those that are set
        TestMachine m;
        const std::vector<uint32_t> code = {Li(S0, 0x100), 0x00000025 | S0 << 21 | A0 << 11, Li(V1, 122), SYSCALL, Addiu(S0, S0, 1), Li(T3, 0x1100), 0x14000000 | S0 << 21 | T3 << 16 | 0xFFFA, 0,
                                            Li(A0, 0x55), Li(A1, 7), Li(V1, 121), SYSCALL, Li(A0, 0x55), Li(V1, 122), SYSCALL, Lui(T0, NOTES >> 16), Sw(V0, 0, T0), Li(A0, 0x56), Li(V1, 122), SYSCALL,
                                            Lui(T0, NOTES >> 16), Sw(V0, 4, T0), Li(V1, 4), SYSCALL};
        Check(run(code, {}, m, 1000000) && m.Peek32(NOTES) == 7 && m.Peek32(NOTES + 4) == 0, "limits: registers that are only asked for: " + std::to_string(m.Peek32(NOTES)) + " " + m.problem);
    }
    {   // calls to the I/O side from inside a handler, where no answer can come through
        TestMachine m;
        const bool ran = run({own_address[0], own_address[1], Li(A0, 2), Li(A2, 0), Li(A3, 0), Li(V1, 16), SYSCALL, Li(V1, 20), SYSCALL, 0x1000FFFF, 0},
                             {Lui(A0, BLOCK >> 16), Ori(A0, A0, 128), Li(A1, 1), Li(V1, 119), SYSCALL, 0x1000FFFA, 0}, m, 100000000);
        Check(!ran && m.problem.find("without end") != std::string::npos && m.io.to_main.size() <= 1024, "limits: calls from inside a handler: " + std::to_string(m.io.to_main.size()) + " " + m.problem);
    }
    for (const bool handler : {true, false}) // the pause's handler, or a system call of its own, never comes back: whoever runs the program can still end it
    {
        std::vector<uint32_t> code = {own_address[0], own_address[1], Li(A0, handler ? 2 : 80), Li(A2, 0), Li(A3, 0), Li(V1, handler ? 16 : 116), SYSCALL, Li(V1, handler ? 20 : 80), SYSCALL, 0x1000FFFF, 0};
        TestMachine m;
        static int asked;
        asked = 0;
        m.Ask([](const void*) { return ++asked > 6000000; }, nullptr, nullptr); // (a half picture is about 2.5 million loops)
        const bool ran = run(code, {0x1000FFFF, 0}, m, 100000000);
        Check(ran && m.Stopped() && m.problem.empty(), std::string("limits: ended inside ") + (handler ? "a handler" : "a call of its own") + ": " + m.problem);
    }
    {   // what only tests want to know isn't collected for ever
        TestMachine m;
        m.collect = false;
        Check(run({Li(V1, 4), SYSCALL}, {}, m, 1000) && m.missed.empty() && m.vu_started.empty(), "limits: nothing is collected");
    }
}
// The same from compiled code, which goes on for up to 100,000 cycles before anybody else has a turn: a function of this file that asks as
// translated loops do. What it waits for comes in the middle of such a stretch, or is answered between two of them.
struct Asking
{
    uint32_t step, times[6];
    int64_t ended[6]; // when what it waited for was there
    bool skip;        // rounds that would only wait are counted, not run, as in translated code (EeWait)
} g_asking;
void AskInLoop(ee::State* s)
{
    constexpr uint32_t CSR = 0x12001000, I_STAT = 0x1000F000, I_MASK = 0x1000F010, D_STAT = 0x1000E010, TO_FAST = 0x1000D400, VU1_CODE = 0x11008000, VU1_DATA = 0x1100C000;
    const auto put = [&](uint32_t address, uint32_t v) { ee::Store<uint32_t>(*s, address, v); };
    const auto ask = [&](uint32_t address, uint32_t bits, bool there, uint32_t n) {
        for (;;)
        {
            s->cycles += 5, g_asking.times[n]++, s->steady = INT64_MAX;
            if (((ee::Load<uint32_t>(*s, address) & bits) != 0) == there)
                return g_asking.ended[n] = s->cycles, true;
            if (g_asking.skip)
                EeWait(*s, 5);
            if (s->cycles >= s->limit)
                return false; // (the others have their turn; it is called again)
        }
    };
    for (;; g_asking.step++)
        switch (g_asking.step)
        {
        case 0: put(CSR, 4); break;
        case 1: if (!ask(CSR, 4, true, 0)) return; break; // the next line of the picture: nobody ends a stretch for it
        case 2: put(I_STAT, 4), put(I_MASK, 4); break;
        case 3: if (!ask(I_STAT, 4, true, 1)) return; break; // the picture's pause, with its interrupt on
        case 4: if (!ask(I_STAT, 4, false, 2)) return; break; // the kernel answers it
        case 5: put(D_STAT, 1u << 25), put(TO_FAST + 0x10, 0x180000), put(TO_FAST + 0x20, 0x400), put(TO_FAST + 0x80, 0), put(TO_FAST, 0x100); break;
        case 6: if (!ask(D_STAT, 1u << 9, true, 3)) return; break; // the end of a transfer, with its interrupt on
        case 7: if (!ask(D_STAT, 1u << 9, false, 4)) return; break;
        case 8: // vector unit 1: 400 steps of nothing, then it sends a list that ends with FINISH
            for (uint32_t n = 0; n < 402; n++)
                put(VU1_CODE + n * 8, n == 400 ? 0x800006FC : 0x8000033C), put(VU1_CODE + n * 8 + 4, 0x2FF | (n == 400 ? 0x40000000 : 0));
            for (uint32_t n = 0; const uint32_t w : {0x8001u, 0x10000000u, 0xEu, 0u, 0u, 0u, 0x61u, 0u})
                put(VU1_DATA + n++ * 4, w);
            put(CSR, 2);
            ask(CSR, 2, false, 5);
            ee::op_ctc2(*s, 0x48C00000 | 31 << 11); // CMSAR1: from its first step on
            break;
        case 9: if (!ask(CSR, 2, true, 5)) return; break;
        default: s->pc = END; return;
        }
}
// Loops that wait for a timer's count, alone and beside a register that stays as it is: the one that changes first decides how many rounds are left out.
struct Timing
{
    uint32_t step, rounds;
    int64_t ended[3];
    bool skip;
} g_timing;
void WaitForTimer(ee::State* s)
{
    constexpr uint32_t COUNT = 0x10000000, MODE = 0x10000010, D_STAT = 0x1000E010;
    for (; g_timing.step < 6; g_timing.step++)
    {
        const uint32_t order = g_timing.step / 2;
        if (g_timing.step % 2 == 0)
        {
            ee::Store<uint32_t>(*s, MODE, 0x80), ee::Store<uint32_t>(*s, COUNT, 0);
            continue;
        }
        for (;;)
        {
            s->cycles += 6, g_timing.rounds++, s->steady = INT64_MAX;
            if (order == 2)
                (void)ee::Load<uint32_t>(*s, D_STAT);
            const uint32_t count = ee::Load<uint32_t>(*s, COUNT);
            if (order == 1)
                (void)ee::Load<uint32_t>(*s, D_STAT);
            if (count & 0x1000)
                break;
            if (g_timing.skip)
                EeWait(*s, 6);
            if (s->cycles >= s->limit)
                return; // (the others have their turn; it is called again)
        }
        g_timing.ended[order] = s->cycles;
    }
    s->pc = END;
}
void TestAsksAgainCompiled()
{
    constexpr uint32_t ASKED[6] = {3749, 897647, 2, 404, 2, 82}; // what it took when every read went to the hardware
    const uint32_t code[2] = {J(LOOP), 0};
    std::vector<uint8_t> bytes(8);
    std::memcpy(bytes.data(), code, 8);
    ps2::Segment text;
    text.address = LOOP, text.data = bytes, text.memory_size = 8, text.executable = true;
    ps2::Program program;
    program.entry = LOOP, program.segments = {text};
    static uint32_t base, number;
    static const MipsRange range[] = {{LOOP, LOOP + 8, 0}};
    static const MipsEntry entry[] = {{LOOP, 0}};
    static MipsFuncInfo func[1];
    func[0] = {AskInLoop, mips_hash_words(2166136261u, bytes.data(), 8), 0, 1};
    MipsPiece piece{};
    piece.name = "asks", piece.base = &base, piece.funcs = func, piece.ranges = range, piece.sorted = range, piece.entries = entry;
    piece.func_count = piece.range_count = piece.entry_count = 1, piece.number = &number;
    g_asking = {};
    TestMachine machine, skips;
    Check(machine.Run(program, &piece, 50000000) && g_asking.step == 10, "asking again, compiled: step " + std::to_string(g_asking.step) + " " + machine.problem);
    std::string got;
    for (const uint32_t n : g_asking.times)
        got += " " + std::to_string(n);
    Check(std::equal(ASKED, ASKED + 6, g_asking.times), "asking again, compiled: as often as without a shortcut:" + got);
    // The same with the rounds that only wait left out: to the cycle, but with far fewer of them.
    const Asking all = g_asking;
    g_asking = {}, g_asking.skip = true;
    Check(skips.Run(program, &piece, 50000000) && g_asking.step == 10 && skips.instructions == machine.instructions && std::equal(all.ended, all.ended + 6, g_asking.ended),
          "waiting without the rounds: ends at " + std::to_string(skips.instructions) + " instead of " + std::to_string(machine.instructions) + " " + skips.problem);
    // (another function in the first one's place)
    static MipsFuncInfo timer[1];
    timer[0] = {WaitForTimer, func[0].hash, 0, 1}, piece.funcs = timer;
    Timing times[2];
    for (const bool skip : {false, true})
    {
        g_timing = {}, g_timing.skip = skip;
        TestMachine m;
        Check(m.Run(program, &piece, 50000000) && g_timing.step == 6, "waiting for a timer: step " + std::to_string(g_timing.step) + " " + m.problem);
        times[skip] = g_timing;
    }
    Check(std::equal(times[0].ended, times[0].ended + 3, times[1].ended), "waiting for a timer, alone, before and behind another register: ends at " + std::to_string(times[1].ended[0]) + " " +
          std::to_string(times[1].ended[1]) + " " + std::to_string(times[1].ended[2]) + " instead of " + std::to_string(times[0].ended[0]) + " " + std::to_string(times[0].ended[1]) + " " + std::to_string(times[0].ended[2]));
    Check(g_asking.times[0] < 20 && g_asking.times[1] < 2000 && g_asking.times[3] <= 404, "waiting without the rounds: " + std::to_string(g_asking.times[0]) + " " + std::to_string(g_asking.times[1]) + " are left");
}
} // namespace two_interrupts

int RunProgram(const std::string& path, const std::string& expected, const std::string& library, const std::string& starts, const std::string& vu_library,
               const std::string& vu_folder, bool show, int pictures, const std::string& picture_file, const Outside& outside)
{
    std::vector<uint8_t> file, want;
    if (!ReadFile(path, file))
        return 2;
    ps2::Program program;
    std::string error;
    if (!ps2::ReadProgram(file, program, error))
        return std::printf("%s: %s\n", path.c_str(), error.c_str()), 2;
    const MipsPiece* code = nullptr;
    if (!library.empty())
    {
#if !defined(_WIN32)
        void* lib = dlopen(library.c_str(), RTLD_NOW);
        code = lib ? (const MipsPiece*)dlsym(lib, "mips_piece_main") : nullptr;
        if (!code)
            return std::printf("%s\n", dlerror()), 2;
#else
        return std::printf("--compiled: only on Linux\n"), 2;
#endif
    }
    const vu::Library* vu_code = nullptr;
    if (!vu_library.empty())
    {
#if !defined(_WIN32)
        void* lib = dlopen(vu_library.c_str(), RTLD_NOW);
        vu_code = lib ? (const vu::Library*)dlsym(lib, "vu_programs") : nullptr;
        if (!vu_code)
            return std::printf("%s\n", dlerror()), 2;
#else
        return std::printf("--vu-compiled: only on Linux\n"), 2;
#endif
    }
    TestMachine machine;
    machine.UseVuPrograms(vu_code);
    machine.io.folder = outside.folder;
    for (int n = 0; n < 2; n++)
        if (!outside.cards[n].empty() && !machine.io.card[n].Insert(outside.cards[n], error))
            std::printf("%s: %s\n", outside.cards[n].c_str(), error.c_str());
    for (ps2::MemoryCard& c : machine.io.card)
        c.clock = [] { return (int64_t)1798000000; }; // (always the same, so that runs can be compared)
    uint64_t half_pictures = 0; // the pad is asked once in each
    machine.io.pad = [&](int port) {
        iop::Pad p;
        p.there = port == 0;
        p.buttons = p.there ? Pressed(outside.press, half_pictures++) : (uint16_t)0;
        return p;
    };
    machine.io.rumble = [&](int, bool small, uint8_t big) { machine.output += "(motors: " + std::to_string(small) + " " + std::to_string(big) + ")\n"; };
    // Pictures: every one that is ready is folded into one number, so that two runs can be compared.
    uint64_t fold = 0xCBF29CE484222325ull;
    int seen = 0;
    gs::Picture last;
    machine.shown = [&](const hw::Machine& h, uint32_t which) {
        if (!pictures)
            return true;
        gs::Picture p = gs::Shown(h.chip, which);
        if (p.pixels.empty())
            return true;
        for (const uint32_t v : p.pixels)
            fold = (fold ^ v) * 0x100000001B3ull;
        last = std::move(p);
        return ++seen < pictures;
    };
    // Sound: kept for the file and folded into one number, so that two runs can be compared.
    std::vector<int16_t> sound;
    uint64_t sound_fold = 0xCBF29CE484222325ull, loud_blocks = 0, blocks = 0;
    machine.io.sound = [&](const int16_t* pairs, int count) {
        bool loud = false;
        for (int n = 0; n < count * 2; n++)
            sound_fold = (sound_fold ^ (uint16_t)pairs[n]) * 0x100000001B3ull, loud |= pairs[n] != 0;
        blocks++, loud_blocks += loud;
        if (!outside.sound.empty() && sound.size() < 48000u * 2 * 600) // (at most ten minutes)
            sound.insert(sound.end(), pairs, pairs + count * 2);
    };
    const bool ran = machine.Run(program, code, pictures || !outside.sound.empty() ? 4000000000 : 200000000) && seen >= pictures;
    if (!outside.sound.empty())
    {
        std::printf("       sound: %llu blocks of 512, %llu not silent, %016llx\n", (unsigned long long)blocks, (unsigned long long)loud_blocks,
                    (unsigned long long)sound_fold);
        if (!WriteSound(outside.sound, sound))
            return 2;
    }
    if (pictures)
    {
        const hw::Machine& h = machine.Hardware();
        std::set<uint32_t> colors(last.pixels.begin(), last.pixels.end());
        std::printf("       %d pictures, %016llx, the last one %u x %u with %zu colours; %llu triangles, %llu pixels; not done: %llu drawing, %llu rest\n", seen,
                    (unsigned long long)fold, last.width, last.height, colors.size(), (unsigned long long)h.chip.triangles,
                    (unsigned long long)h.chip.pixels, (unsigned long long)h.chip.left_out,
                    (unsigned long long)(h.left_out + h.gif.lost + h.vif[0].left_out + h.vif[1].left_out));
        if (!picture_file.empty() && !WritePicture(picture_file, last))
            return 2;
    }
    if (show)
        std::printf("%s\n", machine.output.c_str());
    for (const std::string& m : machine.io.missing)
        std::printf("       not there: %s\n", m.c_str());
    int wrong = 0, total = 0;
    if (!expected.empty())
    {
        if (!ReadFile(expected, want))
            return 2;
        const auto a = Lines(machine.output), b = Lines(std::string(want.begin(), want.end()));
        total = (int)b.size();
        for (size_t n = 0; n < std::max(a.size(), b.size()); n++)
            if ((n >= a.size() || n >= b.size() || a[n] != b[n]) && ++wrong <= 8)
                std::printf("  line %zu: %s\n   console: %s\n", n + 1, n < a.size() ? a[n].c_str() : "(none)",
                            n < b.size() ? b[n].c_str() : "(none)");
    }
    const std::string name = path.substr(path.find_last_of("/\\") + 1);
    std::printf("%s %-18s %d of %d lines as on the console, %llu instructions, %.4f %% interpreted%s%s\n",
                ran && !wrong ? "ok    " : "FAILED", name.c_str(), std::max(0, total - wrong), total,
                (unsigned long long)machine.instructions,
                machine.instructions ? 100.0 * (double)machine.interpreted / (double)machine.instructions : 0.0, ran ? "" : ": ",
                machine.problem.c_str());
    if (const int64_t built = machine.VuPairs(true), stepped = machine.VuPairs(false); built + stepped)
        std::printf("       vector units: %lld pairs, %.1f %% of them built ahead, %zu programs not built\n", (long long)(built + stepped),
                    100.0 * (double)built / (double)(built + stepped), machine.vu_started.size());
    if (!vu_folder.empty())
    {
        int n = 0;
        for (const auto& [which, memory] : machine.vu_started)
        {
            char file_name[40];
            std::snprintf(file_name, sizeof file_name, "/u%d_%04x_%d.bin", which.first, which.second, n++);
            std::ofstream(vu_folder + file_name, std::ios::binary).write((const char*)memory.data(), (std::streamsize)memory.size());
        }
    }
    if (!starts.empty())
    {
        std::ofstream out(starts);
        for (const auto& [at, times] : machine.missed)
            out << Hex(at) << ' ' << times << '\n';
    }
    return ran && !wrong ? 0 : 1;
}
// Registers that are read again and again are answered by two short cuts. Random programs with and without them must be the same.
void TestShortCuts()
{
    uint64_t cycles = 0;
    uint32_t calls = 0;
    for (uint64_t seed = 1; seed <= 120; seed++)
    {
        const bool interrupts = seed & 1;
        const RandomProgram program(seed, interrupts);
        const ps2::Program p = program.Program();
        TestMachine with, without;
        without.AskAnew(true);
        const bool ran = with.Run(p, nullptr, 4000000), ran_too = without.Run(p, nullptr, 4000000); // (most take 200,000; some wait for ever)
        bool same = ran == ran_too && with.problem == without.problem && with.instructions == without.instructions && with.Hardware().pictures == without.Hardware().pictures &&
                    with.Hardware().chip.memory == without.Hardware().chip.memory;
        uint32_t at = RandomProgram::NOTES;
        for (; same && at < RandomProgram::DATA + RandomProgram::DATA_SIZE; at += 4)
            same = with.Peek32(at) == without.Peek32(at);
        cycles += with.instructions, calls += with.Peek32(RandomProgram::NOTES);
        Check(same, "short cuts: random program " + std::to_string(seed) + " is another one with them (at " + Hex(at) + ", " + std::to_string(with.instructions) + "/" +
                        std::to_string(without.instructions) + " cycles, " + with.problem + "/" + without.problem + ")");
    }
    Check(calls > 1000, "short cuts: the programs' interrupts are answered: " + std::to_string(calls));
    std::printf("hardware: %llu cycles of random programs, twice, %u interrupts\n", (unsigned long long)cycles, calls);
}
// How a program hears what it was started as: SetupThread fills in what its first lines hand to `main`.
// What the library of bought games does before their own first line: it looks for the table of system calls in the kernel's memory, by the addresses
// of two functions it has just put in (without a table that search never ended: this is where bought discs stood still), and changes Status with ERET.
// And the calls for time: an alarm after so many lines, a note at the picture's pause.
void TestLibraryStart()
{
    using namespace two_interrupts;
    constexpr uint32_t S0 = 16, T2 = 10, START = 0x100000, ONE = 0x100400, TWO = 0x100420, RINGS = 0x100440;
    std::vector<uint32_t> code;
    const auto add = [&](std::initializer_list<uint32_t> words) { code.insert(code.end(), words); };
    const auto here = [&] { return START + (uint32_t)code.size() * 4; };
    add({Lui(S0, NOTES >> 16)});
    add({Li(V1, 116), Li(A0, 0x83), Lui(A1, 0x10), Ori(A1, A1, 0x400), SYSCALL, Li(V1, 116), Li(A0, 0x5A), Lui(A1, 0x10), Ori(A1, A1, 0x420), SYSCALL}); // SetSyscall
    for (uint32_t which = 0; which < 2; which++) // from 0x80000000 on, to 0x80080000: where is this word?
        add({Lui(T0, 0x8000), Lui(T1, 0x10), Ori(T1, T1, which ? 0x420 : 0x400), Lui(A3, 0x8008), Lw(T2, 0, T0), 0x10000000 | T2 << 21 | T1 << 16 | 4, 0, Addiu(T0, T0, 4),
             0x14000000 | T0 << 21 | A3 << 16 | 0xFFFB, 0, Sw(T0, which * 4, S0)});
    add({Li(V1, 0x5A), Li(A0, 30), Li(A1, 4), Li(A2, 8), SYSCALL, Sw(V0, 8, S0)});                       // the program's own system call
    add({Lw(T0, 4, S0), Lw(T1, (47 - 0x5A) * 4 & 0xFFFF, T0), T1 << 21 | RA << 11 | 9, 0, Sw(V0, 12, S0)}); // GetThreadId through its place in the table
    add({0x40000000 | T0 << 16 | 12 << 11, Ori(T0, T0, 4), 0x40800000 | T0 << 16 | 12 << 11});           // Status: "in an error's handler"
    const uint32_t to = here() + 6 * 4;
    add({Lui(T1, to >> 16), Ori(T1, T1, to & 0xFFFF), 0x40800000 | T1 << 16 | 30 << 11, 0x42000018, Li(T2, 1), Sw(T2, 16, S0)}); // ERET goes over the last two
    add({0x40000000 | T0 << 16 | 12 << 11, Sw(T0, 20, S0)});
    add({Li(V1, 24), Li(A0, 100), Lui(A1, 0x10), Ori(A1, A1, 0x440), Li(A2, 0x77), 0x40000000 | T0 << 16 | 9 << 11, Sw(T0, 24, S0), SYSCALL, Sw(V0, 28, S0)}); // SetAlarm
    add({Li(V1, 115), Addiu(A0, S0, 32), Addiu(A1, S0, 36), SYSCALL});                                     // SetVSyncFlag
    add({Lw(T0, 32, S0), Lw(T1, 40, S0), 0x10000000 | T0 << 21 | 0xFFFD, 0, 0x10000000 | T1 << 21 | 0xFFFB, 0, Li(V1, 4), SYSCALL}); // until both have come
    code.resize((ONE - START) / 4);
    add({Li(V0, 0), JR_RA, 0}), code.resize((TWO - START) / 4);
    add({A0 << 21 | A1 << 16 | V0 << 11 | 0x21, V0 << 21 | A2 << 16 | V0 << 11 | 0x21, JR_RA, 0}), code.resize((RINGS - START) / 4); // a0 + a1 + a2
    add({Lui(T0, NOTES >> 16), 0x40000000 | T1 << 16 | 9 << 11, Sw(T1, 40, T0), Sw(A0, 44, T0), Sw(A1, 48, T0), Sw(A2, 52, T0), JR_RA, 0});
    std::vector<uint8_t> bytes(code.size() * 4);
    std::memcpy(bytes.data(), code.data(), bytes.size());
    ps2::Segment text;
    text.address = START, text.data = bytes, text.memory_size = (uint32_t)bytes.size(), text.executable = true;
    ps2::Program program;
    program.entry = START, program.segments = {text};
    TestMachine m;
    const bool ran = m.Run(program, nullptr, 20000000);
    uint32_t n[14];
    std::string got = m.problem;
    for (uint32_t k = 0; k < 14; k++)
        n[k] = m.Peek32(NOTES + k * 4), got += " " + std::to_string(n[k]);
    Check(ran && n[0] >> 28 == 8 && n[0] < 0x80080000 && n[1] < 0x80080000 && n[0] - 0x83 * 4 == n[1] - 0x5A * 4, "a library's start: the table of system calls is found: " + got);
    Check(n[2] == 42 && n[3] == 1, "a library's start: a system call of its own, with three arguments, and an old one through the table: " + got);
    Check(n[4] == 0 && !(n[5] & 6), "a library's start: ERET: " + got);
    const uint32_t after = n[10] - n[6];
    Check(n[7] && n[11] == n[7] && n[12] == 100 && n[13] == 0x77 && after > 1870000 && after < 1980000, "a library's start: an alarm after 100 lines: " + std::to_string(after) + ": " + got);
    Check(n[8] == 1 && (n[9] & 8), "a library's start: a note at the picture's pause: " + got);
}
// Code that isn't in the program's file (runtime/ps2/found_code.h): the program writes a function into memory, says so and calls it, then writes another
// one to the same place.
void TestFoundCode()
{
    using namespace two_interrupts;
    std::vector<uint32_t> code;
    const auto add = [&](std::initializer_list<uint32_t> words) { code.insert(code.end(), words); };
    for (const uint32_t v : {5u, 6u, 5u})
        add({Lui(T0, 0x23), Lui(T1, 0x2402), Ori(T1, T1, v), Sw(T1, 0x40, T0), Lui(T1, 0x3E0), Ori(T1, T1, 8), Sw(T1, 0x44, T0), Sw(0, 0x48, T0), // li v0, v; jr ra; nop
             Li(V1, 100), Li(A0, 2), SYSCALL, 0x0C000000 | 0x230040 >> 2, 0, Sw(V0, 0x80, T0)});
    add({Li(V1, 4), SYSCALL});
    std::vector<uint8_t> bytes(code.size() * 4);
    std::memcpy(bytes.data(), code.data(), bytes.size());
    ps2::Segment text;
    text.address = 0x100000, text.data = bytes, text.memory_size = (uint32_t)bytes.size(), text.executable = true;
    ps2::Program program;
    program.entry = 0x100000, program.segments = {text};
    ps2::FoundCode found;
    TestMachine m;
    m.found = &found;
    const bool ran = m.Run(program, nullptr, 10000);
    std::string list = found.List();
    Check(ran && found.Grown() && list.find("start 00230040 0\n") != std::string::npos && list.find("start 00230040 1\n") != std::string::npos && list.find("start 00230040 2\n") == std::string::npos,
          "found code: two functions that took turns at one place: " + m.problem + list);
    {   // Vector unit programs: only what can be reached counts, so the same one beside other things is known. A branch, a call that comes back, the pair behind the end.
        std::vector<uint8_t> memory(0x4000);
        const auto pair = [&](uint32_t address, uint32_t low, uint32_t high = 0x2FF) { std::memcpy(&memory[address], &low, 4), std::memcpy(&memory[address + 4], &high, 4); };
        const uint32_t nop = 0x8000033C;
        for (uint32_t at = 0; at < 0x4000; at += 8)
            pair(at, 0x40000000 + at); // (a jump at every place nobody comes to)
        pair(0x100, nop), pair(0x108, 0x52000000 | (0x200 - 0x110) / 8), pair(0x110, nop); // ibne, to 0x200
        pair(0x118, 0x42000000 | 15 << 16 | ((0x80 - 0x120) / 8 & 0x7FF)), pair(0x120, nop), pair(0x128, nop, 0x400002FF), pair(0x130, nop); // bal, back to 0x80; behind it the end
        pair(0x80, nop), pair(0x88, 0x48000000 | 15 << 11), pair(0x90, nop); // jr
        pair(0x200, 0x40000001, 0x800002FF), pair(0x208, nop, 0x400002FF), pair(0x210, nop); // (a number that looks like a jump); the end
        ps2::FoundCode vu;
        vu.NoteVu(1, 0x100, memory.data());
        const std::string one = vu.List();
        pair(0x138, 5), pair(0x98, 6), pair(0x3000, 7), vu.NoteVu(1, 0x100, memory.data());
        Check(vu.Grown() && one == "vector unit 1 start 0100 104 bytes 0 jumps\n" && vu.List() == one, "found code: a vector unit's program: " + vu.List());
        pair(0x210, nop, 0x3FF), vu.NoteVu(1, 0x100, memory.data()), vu.NoteVu(0, 0x100, memory.data()), vu.NoteVu(2, 0x100, memory.data());
        pair(0x300, nop), pair(0x308, 0x48000000 | 14 << 11), pair(0x310, nop); // a jump by a register went there (and one goes on from there, nobody knows where)
        vu.NoteVu(1, 0x100, memory.data(), 0x300), vu.NoteVu(1, 0x100, memory.data(), 0x300);
        const std::string jumped = vu.List();
        Check(jumped.find("vector unit 1 start 0100 128 bytes 1 jumps\n") != std::string::npos, "found code: where a jump by a register went: " + jumped);
        found.NoteVu(1, 0x100, memory.data(), 0x300);
        Check(vu.VuPrograms() == 3, "found code: one that differs, and the other unit's: " + std::to_string(vu.VuPrograms()));
    }
    list = found.List();
    namespace fs = std::filesystem;
    const fs::path file = fs::temp_directory_path() / ("recomparch_ps2_found_" + std::to_string((uintptr_t)&found) + ".bin");
    ps2::FoundCode again;
    const bool kept = found.Write(file) && again.Read(file);
    Check(kept && again.List() == list && !again.Grown() && again.Entries() == found.Entries(), "found code: written and read");
    // What is known already doesn't make it grow; a new place in a known block does, and is no new version.
    TestMachine second;
    second.found = &again;
    second.Run(program, nullptr, 10000);
    Check(!again.Grown() && again.List() == list, "found code: nothing new the second time");
    const uint8_t* const ram = second.Hardware().ram;
    again.Note(0x20230044, ram, 9), again.Note(0x100, ram, 9), again.Note(0x70000000, ram, 9), again.Note(0x02000000, ram, 9), again.Note(0x230042, ram, 9);
    Check(again.Grown() && again.Entries() == found.Entries() + 1, "found code: one more place, and four that are none");
    // Files that are cut off or name places there aren't.
    std::vector<uint8_t> whole;
    ReadFile(file.string(), whole);
    bool all = whole.size() > 65536;
    for (const size_t size : {size_t(0), size_t(3), size_t(11), size_t(17), size_t(70), whole.size() - 1})
        std::ofstream(file, std::ios::binary).write((const char*)whole.data(), (std::streamsize)size), all &= !again.Read(file);
    for (const auto& [at, v] : {std::pair{4u, 3u}, {8u, 5000u}, {12u, 0x4u}, {12u, 0x2000000u}, {12u, 0u}, {16u, 0xFFFFFFFFu}, {20u, 0x300000u}})
    {
        std::vector<uint8_t> odd = whole;
        std::memcpy(&odd[at], &v, 4);
        std::ofstream(file, std::ios::binary).write((const char*)odd.data(), (std::streamsize)odd.size()), all &= !again.Read(file);
    }
    Check(all && again.Entries() == found.Entries() + 1, "found code: broken files are left alone");
    std::error_code ec;
    fs::remove(file, ec);
}
void TestName()
{
    using namespace two_interrupts;
    for (const std::string& name : {std::string("cdrom0:\\MAIN.ELF;1"), std::string(), std::string(300, 'x')})
    {
        const uint32_t code[] = {Li(V1, 60), Li(A0, 0), Lui(A1, 0x30), Li(A2, 0x4000), Lui(A3, NOTES >> 16), SYSCALL, Li(V1, 4), SYSCALL};
        std::vector<uint8_t> bytes(sizeof code), block(400, 0xEE);
        std::memcpy(bytes.data(), code, sizeof code);
        ps2::Segment text, notes;
        text.address = 0x100000, text.data = bytes, text.memory_size = sizeof code, text.executable = true;
        notes.address = NOTES, notes.data = block, notes.memory_size = 400;
        ps2::Program program;
        program.entry = 0x100000, program.segments = {text, notes};
        TestMachine m;
        m.name = name;
        const bool ran = m.Run(program, nullptr, 1000);
        std::string got;
        for (uint32_t k = 0; k < 256; k++)
            if (const char c = (char)(m.Peek32(NOTES + 68 + (k & ~3u)) >> 8 * (k & 3)); c && c != '\xEE')
                got += c;
            else
                break;
        const bool given = !name.empty() && name.size() < 256;
        Check(ran && m.Peek32(NOTES) == given && m.Peek32(NOTES + 4) == (given ? NOTES + 68 : 0) && m.Peek32(NOTES + 8) == 0 && got == (given ? name : ""), "the program's name: " + got + " " + m.problem);
    }
}
// Which files the hub takes for this console's: several consoles' programs are .elf files.
void TestHubRow()
{
#ifdef HUB_ROW
    const auto file = [](uint8_t bits, uint8_t order, uint8_t type, uint8_t machine, uint32_t flags, size_t size = 52) {
        std::vector<uint8_t> f(52);
        const uint8_t head[7] = {0x7F, 'E', 'L', 'F', bits, order, 1};
        std::memcpy(f.data(), head, 7), f[16] = type, f[18] = machine, std::memcpy(&f[36], &flags, 4);
        std::string title = "?";
        const bool yes = kLibraryConsole_ps2.rom.starts(f.data(), size);
        Check(yes == kLibraryConsole_ps2.rom.recognise(f.data(), size, title) && title.empty(), "hub row: both looks agree");
        return yes;
    };
    Check(file(1, 1, 2, 8, 0x20924001) && file(1, 1, 2, 8, 0x20920025), "hub row: PlayStation 2 programs");
    Check(!file(1, 1, 2, 8, 0x10A23001), "hub row: a PSP program isn't ours");
    Check(!file(1, 2, 2, 8, 0x20924001) && !file(2, 1, 2, 8, 0x20924001), "hub row: another order of bytes, 64 bits");
    Check(!file(1, 1, 2, 42, 0) && !file(1, 1, 2, 40, 0x05000000) && !file(1, 1, 1, 8, 0x20924001), "hub row: SuperH, ARM, a part of a program");
    Check(!file(1, 1, 2, 8, 0x20924001, 51) && !file(1, 1, 2, 8, 0x20924001, 0), "hub row: cut short");
    // Discs: the row and the player's side read SYSTEM.CNF each by themselves, and must find the same program.
    for (const char* const text : {"BOOT2 = cdrom0:\\ABCD_123.45;1\r\nVER = 1.01\r\n", "VER = 1\nboot2=cdrom0:\\DIR\\main.elf;1 args\n", "BOOT2=cdrom0:MAIN.ELF", "BOOT2 = \\\\MAIN.ELF;1", " BOOT2\t=\tcdrom0:\\A.ELF;1\t\n",
                                  "BOOT=cdrom:\\DIR\\ABCD_123.45;1\nTCB = 4\n", "BOOT = cdrom:\\A;1\r\nBOOT2 = cdrom0:\\B;1\r\n", "", "=\n", "BOOT2", "BOOT2=", "BOOT2 = cdrom0:\\;1", "VMODE = PAL\n"})
    {
        const ps2::BootInfo info = ps2::ReadSystemCnf(text);
        std::string row = Ps2BootFile(ps2_disc::Text(text));
        for (char& c : row)
            c = c == '\\' ? '/' : (char)std::toupper((unsigned char)c);
        Check(row == (info.kind == ps2::DiscKind::Ps2 ? info.path : ""), std::string("hub row: the disc's program in \"") + text + "\": " + row + " and " + info.path);
    }
    std::vector<uint8_t> elf(3000);
    const uint8_t head[] = {0x7F, 'E', 'L', 'F', 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 0, 8};
    std::memcpy(elf.data(), head, sizeof head), elf[36] = 1, elf[37] = 0x40, elf[38] = 0x92, elf[39] = 0x20;
    using ps2_disc::Iso;
    const auto look = [&](std::vector<uint8_t> iso, RomDisc& out) {
        ps2_disc::Disc d(std::move(iso));
        return kLibraryConsole_ps2.rom.disc(d, out);
    };
    RomDisc good, in_folder, ps1, none, gone, locked, cut;
    Check(look(Iso({{"SYSTEM.CNF;1", ps2_disc::SystemCnf()}, {"MAIN.ELF;1", elf}}), good) && good.refuse.empty() && good.program == elf && good.title.empty() && good.count == 1, "hub row: a disc");
    Check(look(Iso({{"SYSTEM.CNF;1", ps2_disc::SystemCnf("BIN\\MAIN.ELF")}, {"BIN/MAIN.ELF;1", elf}}), in_folder) && in_folder.program == elf, "hub row: its program in a folder");
    Check(!look(Iso({{"SYSTEM.CNF;1", ps2_disc::Text("BOOT = cdrom:\\MAIN.EXE;1\r\n")}, {"MAIN.EXE;1", elf}}), ps1) && !look(Iso({{"MAIN.ELF;1", elf}}), none) && !look(std::vector<uint8_t>(40 * 2048), none), "hub row: other discs aren't ours");
    Check(look(Iso({{"SYSTEM.CNF;1", ps2_disc::SystemCnf()}}), gone) && gone.refuse.find("can't be read") != std::string::npos, "hub row: a disc without its program: " + gone.refuse);
    Check(look(Iso({{"SYSTEM.CNF;1", ps2_disc::SystemCnf()}, {"MAIN.ELF;1", std::vector<uint8_t>(3000, 7)}}), locked) && locked.refuse.find("encrypted or damaged") != std::string::npos, "hub row: a program in another form");
    std::vector<uint8_t> half = Iso({{"SYSTEM.CNF;1", ps2_disc::SystemCnf()}, {"MAIN.ELF;1", elf}});
    half.resize(28 * 2048);
    Check(look(half, cut) && !cut.refuse.empty(), "hub row: a disc that is cut off");
    ps2_disc::Disc dreamcast(Iso({{"SYSTEM.CNF;1", ps2_disc::SystemCnf()}, {"MAIN.ELF;1", elf}}));
    dreamcast.medium_ = DiscMedium::GdRom;
    RomDisc other;
    Check(!kLibraryConsole_ps2.rom.disc(dreamcast, other), "hub row: a Dreamcast disc isn't ours, whatever is on it");
#endif
}
int ShowModule(const std::string& path)
{
    std::vector<uint8_t> file;
    ps2::Module m;
    std::string error;
    if (!ReadFile(path, file))
        return 2;
    if (!ps2::ReadModule(file, m, error))
        return std::printf("%s: %s\n", path.c_str(), error.c_str()), 1;
    std::printf("%s: \"%s\" %x.%02x, entry %x, code %u, data %u, zeros %u, %zu relocations\n",
                path.substr(path.find_last_of("/\\") + 1).c_str(), m.name.c_str(), m.version >> 8, m.version & 0xFFu, m.entry,
                m.text_size, m.data_size, m.bss_size, m.relocs.size());
    for (const auto* list : {&m.offers, &m.wants})
        for (const ps2::Library& l : *list)
            std::printf("  %s %s %x.%02x: %zu functions\n", list == &m.offers ? "offers" : "wants ", l.name.c_str(),
                        l.version >> 8, l.version & 0xFFu, l.functions.size());
    return 0;
}
} // namespace

int main(int argc, char** argv)
{
    std::string program, expected, library, module, starts, vu_library, vu_folder;
    std::string last_picture;
    Outside outside;
    int pictures = 0;
    bool show = false;
    for (int n = 1; n < argc; n++)
    {
        const std::string a = argv[n];
        const bool more = n + 1 < argc;
        if (a == "--show")
            show = true;
        else if (a == "--program" && more)
            program = argv[++n];
        else if (a == "--expected" && more)
            expected = argv[++n];
        else if (a == "--compiled" && more)
            library = argv[++n];
        else if (a == "--interpreted" && more) // a list of where the interpreter had to start, and how often
            starts = argv[++n];
        else if (a == "--vu-compiled" && more) // the vector units' programs, built by tools/ps2/vu_translate.py
            vu_library = argv[++n];
        else if (a == "--vu-programs" && more) // a folder for the ones that were started and aren't built
            vu_folder = argv[++n];
        else if (a == "--picture" && more) // draws the first picture into a file (PPM), to look at
        {
            return WritePicture(argv[++n], FirstPicture()) ? 0 : 2;
        }
        else if (a == "--pictures" && more) // runs the program until it has shown so many
            pictures = std::max(1, std::atoi(argv[++n]));
        else if (a == "--last-picture" && more)
            last_picture = argv[++n];
        else if (a == "--folder" && more) // the program's own files: host: and cdrom0:
            outside.folder = argv[++n];
        else if ((a == "--card" || a == "--card2") && more) // a memory card's file
            outside.cards[a == "--card2"] = argv[++n];
        else if (a == "--press" && more) // buttons over time, see Pressed
            outside.press = argv[++n];
        else if (a == "--sound" && more) // what the sound chip puts out, as a WAV file
            outside.sound = argv[++n];
        else if (a == "--module" && more)
            module = argv[++n];
        else
        {
            std::printf("usage: recomparch_ps2_test [--program P.elf [--expected F] [--compiled LIB] [--interpreted LIST]\n"
                        "       [--vu-compiled LIB] [--vu-programs FOLDER] [--show]\n"
                        "       [--folder FILES] [--card C.ps2] [--card2 C.ps2] [--press 30:4000,35:0] [--sound OUT.wav]\n"
                        "       [--pictures N [--last-picture OUT.ppm]] | --module M.irx | --picture OUT.ppm]\n");
            return 2;
        }
    }
    if (!module.empty())
        return ShowModule(module);
    if (!program.empty())
        return RunProgram(program, expected, library, starts, vu_library, vu_folder, show, pictures, last_picture, outside);
    TestTable();
    TestHubRow();
    TestName();
    TestLibraryStart();
    TestFoundCode();
    TestShortCuts();
    TestFloats();
    TestFloats4();
    TestInstructions();
    TestMoreInstructions();
    TestRecordedResults();
    TestFiles();
    TestVectorUnits();
    TestGraphics();
    TestHardware();
    two_interrupts::TestAnswersEveryInterrupt();
    two_interrupts::TestInSteps();
    two_interrupts::TestAsksAgain();
    two_interrupts::TestAsksAgainCompiled();
    two_interrupts::TestLimits();
    TestCards();
    TestIoSide();
    TestModulesRun();
    TestIpu();
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
