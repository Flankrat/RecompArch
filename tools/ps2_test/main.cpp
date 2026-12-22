// SPDX-License-Identifier: GPL-3.0-or-later
//
// recomparch_ps2_test: checks the PlayStation 2 family's groundwork.
//   recomparch_ps2_test
//       the checks that need no files: floating point against results recorded on a real console
//       (fpu_hardware.inc, vu_hardware.inc) and against PCSX2's exact floats (fpu_pcsx2.inc), the multimedia
//       set, small programs in the interpreter and on the vector units, the file readers on made-up
//       files, damaged ones included
//   recomparch_ps2_test --program P.elf [--expected P.expected] [--compiled P.so] [--interpreted LIST] [--show]
//       runs a whole test program (ps2autotests) and compares what it prints with what it printed on
//       a real console; with --compiled its code comes from a library made by tools/ps2/ee_translate.py;
//       --interpreted writes where the interpreter had to start, and how often
//   recomparch_ps2_test --module M.irx
//       reads an I/O processor module and says what is in it
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <random>
#include <span>
#include <string>
#if !defined(_WIN32)
#include <dlfcn.h>
#endif

#include "ps2/ee_float4.h"
#include "test_kernel.h"

using namespace ee;

static int g_checks = 0, g_failed = 0;
void Check(bool ok, const std::string& what)
{
    g_checks++;
    if (!ok && ++g_failed <= 40)
        std::printf("FAILED: %s\n", what.c_str());
}
void TestVectorUnits(); // vu_test.cpp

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
    Bench()
    {
        s.bus = {ram.data(), scratch.data(), this, nullptr, nullptr};
        s.user = this;
        s.trap = [](State& st, Trap what, uint32_t) { ((Bench*)st.user)->traps++, ((Bench*)st.user)->last = what; };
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

void TestTable()
{
    // No word may be two instructions: rows of one opcode exclude each other.
    struct Row
    {
        const char* name;
        uint32_t mask, value;
    };
    static const Row rows[] = {
#define EE_OP(name, mask, value, flow) {#name, mask, value},
#include "ps2/ee_isa.inc"
#undef EE_OP
    };
    std::mt19937 rng(5900);
    for (const Row& a : rows)
    {
        Check((a.value & ~a.mask) == 0, std::string(a.name) + ": value outside its mask");
        for (const Row& b : rows)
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

    const Blob f = MadeUpModule();
    ps2::Module m;
    Check(ps2::ReadModule(f.v, m, error), "a small module: " + error);
    Check(m.name == "madeup" && m.version == 0x102 && m.entry == 0x20 && m.bss_size == 0x40 && m.relocs.size() == 7,
          "the module's facts");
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
int RunProgram(const std::string& path, const std::string& expected, const std::string& library, const std::string& starts, bool show)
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
    TestMachine machine;
    const bool ran = machine.Run(program, code, 200000000);
    if (show)
        std::printf("%s\n", machine.output.c_str());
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
    if (!starts.empty())
    {
        std::ofstream out(starts);
        for (const auto& [at, times] : machine.missed)
            out << Hex(at) << ' ' << times << '\n';
    }
    return ran && !wrong ? 0 : 1;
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
    std::string program, expected, library, module, starts;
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
        else if (a == "--module" && more)
            module = argv[++n];
        else
        {
            std::printf("usage: recomparch_ps2_test [--program P.elf [--expected F] [--compiled LIB] [--interpreted LIST] [--show] | --module M.irx]\n");
            return 2;
        }
    }
    if (!module.empty())
        return ShowModule(module);
    if (!program.empty())
        return RunProgram(program, expected, library, starts, show);
    TestTable();
    TestFloats();
    TestFloats4();
    TestInstructions();
    TestFiles();
    TestVectorUnits();
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
