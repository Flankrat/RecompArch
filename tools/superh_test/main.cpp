// SPDX-License-Identifier: GPL-3.0-or-later
// superh_test: checks the shared SuperH instructions (runtime/superh, SH-2 and SH-4) on a made-up
// memory, without a console or a game. tools/tests/test_superh.py builds and runs it.
//
//   superh_test                    the checks below: the interesting cases of each instruction,
//                                  worked out from the processor manuals or with plain 64-bit C
//   superh_test --golden           writes golden.inc (one number per instruction), for after a wanted
//                                  change of an instruction's meaning; run --vectors first
//   superh_test --vectors FOLDER   the SingleStepTests/sh4 files (MIT; not part of this repository):
//                                  500 random cases per opcode, recorded from the Reicast emulator
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <string>
#include <vector>

// ---- a console with nothing but memory
struct Bus
{
    virtual ~Bus() = default;
    virtual uint32_t read(uint32_t a, int size) = 0;
    virtual void write(uint32_t a, uint32_t v, int size) = 0;
    virtual uint32_t fetch(uint32_t a) { return read(a, 2); }
    int illegal = 0, illegal_slot = 0;
    uint64_t bad_address = ~0ull;      // an access here fails (~0: none)
};
struct ShCpu;
static uint32_t BusRead(ShCpu* cpu, uint32_t a, int size);
static void BusWrite(ShCpu* cpu, uint32_t a, uint32_t v, int size);
static uint32_t BusFetch(ShCpu* cpu, uint32_t a);
static void BusIllegal(ShCpu* cpu, int in_slot);
#define SH_FAULTS 1
#define SH_RD8(cpu, a) BusRead(cpu, a, 1)
#define SH_RD16(cpu, a) BusRead(cpu, a, 2)
#define SH_RD32(cpu, a) BusRead(cpu, a, 4)
#define SH_WR8(cpu, a, v) BusWrite(cpu, a, v, 1)
#define SH_WR16(cpu, a, v) BusWrite(cpu, a, v, 2)
#define SH_WR32(cpu, a, v) BusWrite(cpu, a, v, 4)
#define SH_FETCH(cpu, a) BusFetch(cpu, a)
#define SH_ILLEGAL(cpu, op, pc, in_slot) BusIllegal(cpu, in_slot)
#define SH_FPSCR_WRITTEN(cpu) sh4_host_fpu_set((cpu)->fpscr)
#define SH_FPSCR_READ(cpu) sh4_host_fpu_keep(cpu)
static inline void sh4_host_fpu_set(uint32_t fpscr);
static inline void sh4_host_fpu_keep(ShCpu* cpu);
#include "runtime/superh/sh_state.h"
#include "runtime/superh/sh_fpu.h"
#include "runtime/superh/sh2_interp.inc"
#include "runtime/superh/sh4_interp.inc"

static Bus& BusOf(ShCpu* cpu) { return *static_cast<Bus*>(cpu->user); }
static uint32_t BusRead(ShCpu* cpu, uint32_t a, int size)
{
    if (a == BusOf(cpu).bad_address) { cpu->fault = 2; return 0xDEAD; }
    return BusOf(cpu).read(a, size);
}
static void BusWrite(ShCpu* cpu, uint32_t a, uint32_t v, int size)
{
    if (a == BusOf(cpu).bad_address) { cpu->fault = 2; return; }
    BusOf(cpu).write(a, size == 4 ? v : v & ((1u << size * 8) - 1), size);
}
static uint32_t BusFetch(ShCpu* cpu, uint32_t a) { return BusOf(cpu).fetch(a); }
static void BusIllegal(ShCpu* cpu, int in_slot)
{
    BusOf(cpu).illegal++;
    BusOf(cpu).illegal_slot += in_slot;
    cpu->fault = 1;
}

struct Memory : Bus
{
    std::vector<uint8_t> bytes = std::vector<uint8_t>(0x10000);
    bool big;
    explicit Memory(bool big_endian) : big(big_endian) {}
    uint32_t read(uint32_t a, int size) override
    {
        uint32_t v = 0;
        for (int i = 0; i < size; i++) v |= uint32_t(bytes[(a + i) & 0xFFFF]) << 8 * (big ? size - 1 - i : i);
        return v;
    }
    void write(uint32_t a, uint32_t v, int size) override
    {
        for (int i = 0; i < size; i++) bytes[(a + i) & 0xFFFF] = uint8_t(v >> 8 * (big ? size - 1 - i : i));
    }
};

static int g_checks, g_failures;
static const char* g_group = "";
#define CHECK(x) Check(bool(x), __LINE__, #x)
static void Check(bool ok, int line, const char* text)
{
    g_checks++;
    if (ok) return;
    if (++g_failures <= 40) std::printf("FAILED %s (line %d): %s\n", g_group, line, text);
}
static uint32_t Random()   // xorshift: the same numbers on every run
{
    static uint32_t s = 0x2545F491;
    s ^= s << 13; s ^= s >> 17; s ^= s << 5;
    return s;
}
static uint32_t Interesting()   // often a limit, otherwise anything
{
    static const uint32_t k[] = {0, 1, 2, 0x7F, 0x80, 0xFF, 0x7FFF, 0x8000, 0xFFFF, 0x7FFFFFFF, 0x80000000, 0x80000001, 0xFFFFFFFF};
    return Random() % 3 ? Random() : k[Random() % std::size(k)];
}
static uint32_t F(float f) { uint32_t b; std::memcpy(&b, &f, 4); return b; }
static float AsFloat(uint32_t b) { float f; std::memcpy(&f, &b, 4); return f; }
static uint64_t D(double f) { uint64_t b; std::memcpy(&b, &f, 8); return b; }

// One processor with a program at 0x1000
struct Run
{
    int arch;
    Memory mem;
    ShCpu cpu{};
    Run(int a, std::initializer_list<uint16_t> code) : arch(a), mem(a == 2)
    {
        cpu.user = &mem;
        cpu.pc = 0x1000;
        cpu.vbr = 0x4000;
        cpu.r[15] = 0x8000;
        if (a == 4)
        {
            cpu.sr = SH_SR_MD;
            cpu.fpscr = SH_FPSCR_DN | 1;       // what programs normally run with
            sh4_host_fpu_set(cpu.fpscr);
        }
        uint32_t at = 0x1000;
        for (uint16_t op : code) mem.write(at, op, 2), at += 2;
    }
    void fpscr(uint32_t v) { sh4_set_fpscr(&cpu, v); }
    int step() { return arch == 2 ? sh2_step(&cpu) : sh4_step(&cpu); }
    Run& go(int steps = 1) { while (steps--) step(); return *this; }
};

static void Arithmetic(int arch)
{
    g_group = arch == 2 ? "arithmetic, SH-2" : "arithmetic, SH-4";
    for (int i = 0; i < 2000; i++)
    {
        const uint32_t a = Interesting(), b = Interesting(), t = Random() & 1;
        auto one = [&](uint16_t op) { Run r(arch, {op}); r.cpu.r[1] = a; r.cpu.r[2] = b; r.cpu.t = t; r.go(); return r.cpu; };
        // (Rn = R1 = a, Rm = R2 = b)
        ShCpu c = one(0x312E);                                      // addc
        uint64_t sum = uint64_t(a) + b + t;
        CHECK(c.r[1] == uint32_t(sum) && c.t == (sum >> 32));
        c = one(0x312F);                                            // addv
        int64_t s = int64_t(int32_t(a)) + int32_t(b);
        CHECK(c.r[1] == a + b && c.t == (s != int32_t(s)));
        c = one(0x312A);                                            // subc
        CHECK(c.r[1] == a - b - t && c.t == (uint64_t(b) + t > a));
        c = one(0x312B);                                            // subv
        s = int64_t(int32_t(a)) - int32_t(b);
        CHECK(c.r[1] == a - b && c.t == (s != int32_t(s)));
        c = one(0x612A);                                            // negc
        CHECK(c.r[1] == 0u - b - t && c.t == (uint64_t(b) + t > 0));
        CHECK(one(0x3126).t == (a > b) && one(0x3127).t == (int32_t(a) > int32_t(b)));      // cmp/hi, gt
        CHECK(one(0x3122).t == (a >= b) && one(0x3123).t == (int32_t(a) >= int32_t(b)));    // cmp/hs, ge
        c = one(0x312D);                                            // dmuls.l
        CHECK((uint64_t(c.mach) << 32 | c.macl) == uint64_t(int64_t(int32_t(a)) * int32_t(b)));
        c = one(0x3125);                                            // dmulu.l
        CHECK((uint64_t(c.mach) << 32 | c.macl) == uint64_t(a) * b);
        CHECK(one(0x0127).macl == a * b);                           // mul.l
        CHECK(one(0x212F).macl == uint32_t(int32_t(int16_t(a)) * int16_t(b)));              // muls.w
        CHECK(one(0x212E).macl == uint32_t(uint16_t(a)) * uint16_t(b));                     // mulu.w
        c = one(0x4124);                                            // rotcl
        CHECK(c.r[1] == (a << 1 | t) && c.t == a >> 31);
        c = one(0x4125);                                            // rotcr
        CHECK(c.r[1] == (a >> 1 | t << 31) && c.t == (a & 1));
        CHECK(one(0x212D).r[1] == (b << 16 | a >> 16));             // xtrct
        bool same = false;
        for (int k = 0; k < 32; k += 8) same |= uint8_t(a >> k) == uint8_t(b >> k);
        CHECK(one(0x212C).t == same);                               // cmp/str
        if (arch == 4)
        {
            const int by = int32_t(b);
            c = one(0x412C);                                        // shad
            CHECK(c.r[1] == (by >= 0 ? a << (b & 31) : (b & 31) ? uint32_t(int32_t(a) >> (32 - (b & 31))) : uint32_t(int32_t(a) >> 31)));
            c = one(0x412D);                                        // shld
            CHECK(c.r[1] == (by >= 0 ? a << (b & 31) : (b & 31) ? a >> (32 - (b & 31)) : 0));
        }
    }
    // The manual's 64 by 32 bit division: div0u, then 32 times rotcl + div1, then rotcl
    for (int i = 0; i < 300; i++)
    {
        uint32_t divisor = Interesting() | 1, high = Random() % divisor, low = Interesting();
        Run r(arch, {0x0019});
        for (int k = 0; k < 32; k++) r.mem.write(0x1002 + k * 4, 0x4224, 2), r.mem.write(0x1004 + k * 4, 0x3134, 2);
        r.mem.write(0x1082, 0x4224, 2);
        r.cpu.r[1] = high, r.cpu.r[2] = low, r.cpu.r[3] = divisor;
        r.go(66);
        CHECK(r.cpu.r[2] == uint32_t((uint64_t(high) << 32 | low) / divisor));
    }
    // and its signed 32 by 32 one
    for (int i = 0; i < 300; i++)
    {
        int32_t b = int32_t(Interesting()), a = int32_t(Interesting());
        if (!b || (a == INT32_MIN && b == -1)) continue;
        // mov r2,r4; rotcl r4; subc r1,r1; xor r5,r5; subc r5,r2; div0s r3,r1; 32x(rotcl r2; div1 r3,r1); rotcl r2; addc r5,r2
        Run r(arch, {0x6423, 0x4424, 0x311A, 0x255A, 0x325A, 0x2137});
        uint32_t at = 0x100C;
        for (int k = 0; k < 32; k++) r.mem.write(at, 0x4224, 2), r.mem.write(at + 2, 0x3134, 2), at += 4;
        r.mem.write(at, 0x4224, 2);
        r.mem.write(at + 2, 0x325E, 2);
        r.cpu.r[2] = uint32_t(a), r.cpu.r[3] = uint32_t(b);
        r.go(6 + 64 + 2);
        CHECK(int32_t(r.cpu.r[2]) == a / b);
    }
    // MAC with and without the S bit
    auto mac = [&](uint16_t op, uint32_t x, uint32_t y, uint32_t s, uint32_t mach, uint32_t macl) {
        Run r(arch, {op});
        const int size = op == 0x412F ? 2 : 4;
        r.mem.write(0x2000, x, size), r.mem.write(0x3000, y, size);
        r.cpu.r[1] = 0x2000, r.cpu.r[2] = 0x3000, r.cpu.mach = mach, r.cpu.macl = macl, r.cpu.sr |= s ? SH_SR_S : 0;
        r.go();
        CHECK(r.cpu.r[1] == 0x2000u + size && r.cpu.r[2] == 0x3000u + size);
        return uint64_t(r.cpu.mach) << 32 | r.cpu.macl;
    };
    CHECK(mac(0x412F, 0xFFFF, 2, 0, 0, 1) == 0xFFFFFFFFFFFFFFFFull);
    CHECK(mac(0x412F, 0x7FFF, 0x7FFF, 1, 0, 0x7FFFFFFF) == 0x000000017FFFFFFFull);
    CHECK(mac(0x412F, 0x8000, 0x7FFF, 1, 0, 0x80000000) == 0x0000000180000000ull);
    CHECK(mac(0x412F, 2, 3, 1, 5, 10) == 0x0000000500000010ull);
    CHECK(mac(0x012F, 0xFFFFFFFF, 2, 0, 0, 1) == 0xFFFFFFFFFFFFFFFFull);
    CHECK(mac(0x012F, 0x7FFFFFFF, 0x7FFFFFFF, 1, 0, 0) == 0x00007FFFFFFFFFFFull);
    CHECK(mac(0x012F, 0x80000000, 0x7FFFFFFF, 1, 0, 0) == 0xFFFF800000000000ull);
    CHECK(mac(0x012F, 2, 3, 1, 0, 10) == 16);
    Run same(arch, {0x411F});                                       // one register for both operands
    same.mem.write(0x2000, 3, 2), same.mem.write(0x2002, 5, 2), same.cpu.r[1] = 0x2000;
    same.go();
    CHECK(same.cpu.macl == 15 && same.cpu.r[1] == 0x2004);
}

static void MemoryAndBranches(int arch)
{
    g_group = arch == 2 ? "memory and branches, SH-2" : "memory and branches, SH-4";
    {
        Run r(arch, {0x6124, 0x6235, 0x2146, 0x6446});              // mov.b @r2+,r1; mov.w @r3+,r2; mov.l r4,@-r1; mov.l @r4+,r4
        r.mem.write(0x2000, 0x80, 1), r.mem.write(0x2100, 0x8001, 2), r.mem.write(0x2200, 0x12345678, 4);
        r.cpu.r[2] = 0x2000, r.cpu.r[3] = 0x2100, r.cpu.r[4] = 0x2200;
        r.go();
        CHECK(r.cpu.r[1] == 0xFFFFFF80 && r.cpu.r[2] == 0x2001);
        r.go();
        CHECK(r.cpu.r[2] == 0xFFFF8001 && r.cpu.r[3] == 0x2102);
        r.cpu.r[1] = 0x3004;
        r.go(2);
        CHECK(r.cpu.r[1] == 0x3000 && r.mem.read(0x3000, 4) == 0x2200 && r.cpu.r[4] == 0x12345678);
        CHECK(r.mem.bytes[0x3002] == (arch == 2 ? 0x22 : 0x00) && r.mem.bytes[0x3001] == (arch == 2 ? 0x00 : 0x22));
    }
    {
        Run r(arch, {0x0009, 0xD101, 0x9202, 0xC701, 0x5678, 0x1234, 0xFFFE});   // mov.l, mov.w, mova: PC-relative
        r.go(4);
        CHECK(r.cpu.r[1] == (arch == 2 ? 0x56781234u : 0x12345678u) && r.cpu.r[2] == 0xFFFFFFFE && r.cpu.r[0] == 0x100C);
    }
    {
        Run r(arch, {0x411B, 0x411B});                              // tas.b
        r.cpu.r[1] = 0x2000;
        r.go();
        CHECK(r.cpu.t == 1 && r.mem.bytes[0x2000] == 0x80);
        r.go();
        CHECK(r.cpu.t == 0);
    }
    {
        Run r(arch, {0xA002, 0x7101, 0x7110, 0x7120, 0x7140});      // bra over two; the slot runs
        CHECK(r.step() == 2 && r.cpu.pc == 0x1008 && r.cpu.r[1] == 1);
    }
    {
        Run r(arch, {0x8D02, 0x0018, 0x7110});                      // bt/s: T is read before the slot sets it
        r.go();
        CHECK(r.cpu.pc == 0x1004 && r.cpu.t == 1);
        Run q(arch, {0x8F02, 0x0018});                              // bf/s taken
        q.go();
        CHECK(q.cpu.pc == 0x1008);
        Run p(arch, {0x89FE});                                      // bt to itself, not taken
        p.go();
        CHECK(p.cpu.pc == 0x1002);
    }
    {
        Run r(arch, {0x410B, 0x7104});                              // jsr @r1, the slot changes r1
        r.cpu.r[1] = 0x3000;
        r.go();
        CHECK(r.cpu.pc == 0x3000 && r.cpu.pr == 0x1004 && r.cpu.r[1] == 0x3004);
        r.mem.write(0x3000, 0x000B, 2), r.mem.write(0x3002, 0x4F26, 2);     // rts; lds.l @r15+,pr in its slot
        r.mem.write(0x8000, 0x5555, 4);
        r.go();
        CHECK(r.cpu.pc == 0x1004 && r.cpu.pr == 0x5555);
        Run b(arch, {0x0103, 0x0009});                              // bsrf r1
        b.cpu.r[1] = 0x100;
        b.go();
        CHECK(b.cpu.pc == 0x1104 && b.cpu.pr == 0x1004);
    }
    {
        Run r(arch, {0xA010, 0xC701});                              // mova in a slot
        r.go();
        if (arch == 2) CHECK(r.cpu.pc == 0x1024 && r.cpu.r[0] == 0x1028);   // from the target + 2, rounded down
        else CHECK(r.mem.illegal_slot == 1 && r.cpu.pc == 0x1000);
        Run b(arch, {0xA010, 0xA010});                              // a branch in a slot
        b.go();
        CHECK(b.mem.illegal_slot == 1 && b.cpu.pc == 0x1000 && b.cpu.fault);
    }
    {
        Run r(arch, {0x412C});                                      // shad: only the SH-4 has it
        r.go();
        CHECK(r.mem.illegal == (arch == 2 ? 1 : 0));
    }
    {
        Run r(arch, {0x410B, 0x6222, 0x2326});                      // an access that fails changes nothing
        r.cpu.r[1] = 0x3000, r.cpu.r[2] = 0x2000, r.cpu.r[3] = 0x2000, r.mem.bad_address = 0x2000;
        r.go();
        CHECK(r.cpu.fault == 2 && r.cpu.pc == 0x1000 && r.cpu.r[2] == 0x2000);
        r.cpu.fault = 0, r.mem.bad_address = ~0ull, r.mem.write(0x2000, 7, 4);
        r.go();
        CHECK(r.cpu.pc == 0x3000 && r.cpu.r[2] == 7);
        Run w(arch, {0x2326});
        w.cpu.r[3] = 0x2004, w.mem.bad_address = 0x2000;
        w.go();
        CHECK(w.cpu.fault == 2 && w.cpu.r[3] == 0x2004 && w.cpu.pc == 0x1000);
    }
}

static void System()
{
    g_group = "system";
    {
        Run r(2, {0xC320, 0x0009});                                 // SH-2: trapa #32, then rte with a slot
        r.mem.write(0x4080, 0x3000, 4), r.mem.write(0x3000, 0x002B, 2), r.mem.write(0x3002, 0x7101, 2);
        r.cpu.sr = 0xF0, r.cpu.t = 1;
        r.go();
        CHECK(r.cpu.pc == 0x3000 && r.cpu.r[15] == 0x7FF8 && r.mem.read(0x7FF8, 4) == 0x1002 && r.mem.read(0x7FFC, 4) == 0xF1);
        r.cpu.sr = 0, r.cpu.t = 0;
        r.go();
        CHECK(r.cpu.pc == 0x1002 && r.cpu.r[15] == 0x8000 && r.cpu.sr == 0xF0 && r.cpu.t == 1 && r.cpu.r[1] == 1);
        Run s(2, {0x410E, 0x0002});                                 // ldc r1,sr; stc sr,r0: only real bits
        s.cpu.r[1] = 0xFFFFFFFF;
        s.go(2);
        CHECK(s.cpu.r[0] == 0x3F3);
    }
    {
        Run r(4, {0xC320, 0x0009});                                 // SH-4
        r.mem.write(0x4100, 0x002B, 2), r.mem.write(0x4102, 0x0009, 2);
        r.cpu.r[0] = 11, r.cpu.rbank[0] = 22;
        r.go();
        CHECK(r.cpu.pc == 0x4100 && r.cpu.spc == 0x1002 && r.cpu.sgr == 0x8000 && r.cpu.ssr == SH_SR_MD);
        CHECK(r.cpu.r[0] == 22 && r.cpu.rbank[0] == 11);            // bank 1 in the handler
        r.go();
        CHECK(r.cpu.pc == 0x1002 && r.cpu.sr == SH_SR_MD && r.cpu.r[0] == 11);
        Run u(4, {0x410E, 0x0202, 0x0382});                         // to user mode with RB set: bank 0
        u.cpu.r[0] = 1, u.cpu.rbank[0] = 2, u.cpu.r[1] = 0xFFFFFFFF & ~SH_SR_MD;
        u.go(3);
        CHECK(u.cpu.r[0] == 1 && u.cpu.r[2] == 0x300083F3 && u.cpu.r[3] == 2);
        Run f(4, {0xF010});                                         // FPU off
        f.cpu.sr |= SH_SR_FD;
        f.go();
        CHECK(f.cpu.fault && f.cpu.pc == 0x1000);
    }
}

static void Float()
{
    g_group = "floating point";
    auto two = [](uint16_t op, uint32_t a, uint32_t b, uint32_t fpscr = SH_FPSCR_DN | 1) {   // FR2 = FR2 op FR4
        Run r(4, {op});
        r.fpscr(fpscr);
        r.cpu.fr[2] = a, r.cpu.fr[4] = b;
        return r.go().cpu;
    };
    CHECK(two(0xF240, F(1.5f), F(2.25f)).fr[2] == F(3.75f));
    CHECK(two(0xF243, F(1), F(3)).fr[2] == 0x3EAAAAAA);                             // towards zero
    CHECK(two(0xF243, F(1), F(3), SH_FPSCR_DN).fr[2] == 0x3EAAAAAB);                // to nearest
    CHECK(two(0xF243, F(1), 0).fr[2] == 0x7F800000);
    CHECK(two(0xF241, 0x7F800000, 0x7F800000).fr[2] == SH_NAN32);
    CHECK(two(0xF240, 0x7FC00001, F(1)).fr[2] == SH_NAN32);
    CHECK(two(0xF240, 0x00000001, 0x00000001).fr[2] == 0);                          // denormals: zero with DN
    CHECK(two(0xF240, 0x00000001, 0x00000001, 0).fr[2] == 2);
    CHECK(two(0xF242, 0x00800000, F(0.5f)).fr[2] == 0);
    CHECK(two(0xF242, 0x00800000, F(0.5f), 0).fr[2] == 0x00400000);
    CHECK(two(0xF245, F(2), F(1)).t == 1 && two(0xF245, SH_NAN32, F(1)).t == 0 && two(0xF244, 0x80000000, 0).t == 1);
    CHECK(two(0xF24D, F(1), 0).fr[2] == F(-1) && two(0xF25D, F(-2), 0).fr[2] == F(2));
    CHECK(two(0xF26D, F(2), 0).fr[2] == 0x3FB504F3 && two(0xF26D, F(-2), 0).fr[2] == SH_NAN32);
    struct { float in; uint32_t out; } const whole[] = {{-1.9f, 0xFFFFFFFF}, {3e9f, 0x7FFFFFFF}, {-3e9f, 0x80000000}, {-2147483648.f, 0x80000000}, {1.99f, 1}, {INFINITY, 0x7FFFFFFF}};
    for (auto& w : whole) CHECK(two(0xF23D, F(w.in), 0).fpul == w.out && two(0xF23D, F(w.in), 0, SH_FPSCR_DN).fpul == w.out);
    CHECK(two(0xF23D, SH_NAN32, 0).fpul == 0x80000000);
    {
        Run r(4, {0xF24E});                                         // fmac: one rounding only
        r.fpscr(SH_FPSCR_DN);
        r.cpu.fr[0] = r.cpu.fr[4] = 0x3F800001, r.cpu.fr[2] = 0xBF800002;
        r.go();
        CHECK(r.cpu.fr[2] == 0x28800000);
    }
    {
        Run r(4, {0xF240, 0xF23D, 0xF2BD, 0xF4AD});                 // doubles: fadd, ftrc, fcnvds, fcnvsd
        r.fpscr(SH_FPSCR_DN | SH_FPSCR_PR);
        sh_set_dr(&r.cpu, 2, D(1.1)), sh_set_dr(&r.cpu, 4, D(2.2));
        CHECK(r.cpu.fr[2] == 0x3FF19999);                           // the even register: the upper half
        r.go();
        CHECK(sh_get_dr(&r.cpu, 2) == D(1.1 + 2.2));
        r.go();
        CHECK(r.cpu.fpul == 3);
        r.go();
        CHECK(r.cpu.fpul == F(3.3f));
        r.go();
        CHECK(sh_get_dr(&r.cpu, 4) == D(double(3.3f)));
    }
    {
        Run r(4, {0xF3FD, 0xF528, 0xF459, 0xF35B, 0xF45C, 0xFBFD}); // fschg; 64-bit moves; frchg
        for (int i = 0; i < 16; i++) r.cpu.fr[i] = 100 + i, r.cpu.xf[i] = 200 + i;
        r.cpu.r[2] = 0x2000, r.cpu.r[5] = 0x2008, r.cpu.r[3] = 0x3008;
        for (int i = 0; i < 4; i++) r.mem.write(0x2000 + i * 4, i + 1, 4);
        r.go(2);
        CHECK(r.cpu.xf[4] == 1 && r.cpu.xf[5] == 2 && r.cpu.fr[4] == 104);          // an odd number: the other bank
        r.go();
        CHECK(r.cpu.fr[4] == 3 && r.cpu.fr[5] == 4 && r.cpu.r[5] == 0x2010);
        r.go();
        CHECK(r.cpu.r[3] == 0x3000 && r.mem.read(0x3000, 4) == 1 && r.mem.read(0x3004, 4) == 2);
        r.go();
        CHECK(r.cpu.fr[4] == 1 && r.cpu.fr[5] == 2);
        r.go();
        CHECK(r.cpu.fr[0] == 200 && r.cpu.xf[0] == 100 && (r.cpu.fpscr & SH_FPSCR_FR));
    }
    {
        Run r(4, {0xF5FD, 0xF1ED});                                 // ftrv xmtrx,fv4; fipr fv4,fv0
        for (int i = 0; i < 16; i++) r.cpu.xf[i] = F(float(i + 1));
        for (int i = 0; i < 4; i++) r.cpu.fr[i] = F(1), r.cpu.fr[4 + i] = F(float(i + 1));
        r.go();
        CHECK(r.cpu.fr[4] == F(90) && r.cpu.fr[5] == F(100) && r.cpu.fr[6] == F(110) && r.cpu.fr[7] == F(120));
        r.go();
        CHECK(r.cpu.fr[3] == F(420));
    }
    double worst = 0, worst_root = 0;
    for (uint32_t a = 0; a < 0x10000; a++)                          // fsca: the manual allows an error of 2^-21
    {
        uint32_t s, c;
        sh_fsca_math(a, &s, &c);
        worst = std::fmax(worst, std::fmax(std::fabs(AsFloat(s) - std::sin(a * 3.14159265358979323846 / 32768)), std::fabs(AsFloat(c) - std::cos(a * 3.14159265358979323846 / 32768))));
    }
    for (int i = 0; i < 10000; i++)
    {
        float x = std::fabs(AsFloat(Random() % 0x7F000000 + 0x00800000));
        worst_root = std::fmax(worst_root, std::fabs(AsFloat(sh_fsrra(F(x))) * std::sqrt(double(x)) - 1));
    }
    CHECK(worst < 1.0 / (1 << 21) && worst_root < 1.0 / (1 << 21));
    uint32_t s, c;
    CHECK(worst < 1.0 / (1 << 24));                                 // ours: the nearest float
    sh_fsca_math(0x8000, &s, &c);
    CHECK(s == 0 && c == F(-1));
    sh_fsca_math(0x4000, &s, &c);
    CHECK(s == F(1) && c == 0);
}

// ---- every instruction on both versions, 64 random cases each, boiled down to one number per
// instruction and compared with golden.inc. That file was written by this program (--golden) once
// the results agreed with the recordings below; a difference means an instruction's meaning changed.
struct HashBus : Bus
{
    uint32_t op = 0, pc = 0, hash = 0x811C9DC5;
    void add(uint32_t v) { for (int i = 0; i < 4; i++) hash = (hash ^ (v >> i * 8 & 0xFF)) * 0x01000193; }
    uint32_t fetch(uint32_t a) override { return a == pc ? op : 0x311C; }        // a slot holds add r1,r1
    uint32_t read(uint32_t a, int size) override
    {
        uint32_t v = (a ^ 0x5BD1E995) * 0x9E3779B1;                              // every address reads as its own number
        v ^= v >> 15;
        return size == 4 ? v : v & ((1u << size * 8) - 1);
    }
    void write(uint32_t a, uint32_t v, int size) override { add(a), add(v), add(uint32_t(size)); }
};
struct Golden { int arch; const char* pattern; uint32_t hash; };
static const Golden golden[] = {
#include "golden.inc"
};
template <class Rows> static void Everything(int arch, const Rows& rows, bool write)
{
    g_group = arch == 2 ? "golden, SH-2" : "golden, SH-4";
    for (auto& row : rows)
    {
        char pattern[16];
        std::snprintf(pattern, sizeof pattern, "%04X/%04X", unsigned(row.value), unsigned(row.mask));
        uint32_t seed = 0x1234567 + row.value * 0x10001u;
        auto rnd = [&] { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed; };
        HashBus bus;
        for (int i = 0; i < 64; i++)
        {
            ShCpu cpu{};
            uint32_t* const words = cpu.r;             // every register is one 32-bit word: fill them all
            for (int k = 0; k < 16; k++) words[k] = rnd() % 4 ? rnd() : rnd() % 3 - 1;
            for (uint32_t* x : {&cpu.pr, &cpu.gbr, &cpu.vbr, &cpu.mach, &cpu.macl, &cpu.ssr, &cpu.spc, &cpu.sgr, &cpu.dbr, &cpu.fpul}) *x = rnd();
            for (auto& x : cpu.rbank) x = rnd();
            for (auto& x : cpu.fr) x = rnd() % 4 ? 0x3F000000 + rnd() % 0x2000000 : rnd();
            for (auto& x : cpu.xf) x = 0x3F000000 + rnd() % 0x2000000;
            cpu.t = rnd() & 1;
            cpu.sr = rnd() & (arch == 2 ? SH2_SR_MASK : SH4_SR_MASK & ~(i % 16 ? SH_SR_FD : 0));
            cpu.fpscr = arch == 2 ? 0 : rnd() & (SH_FPSCR_PR | SH_FPSCR_SZ | SH_FPSCR_FR | SH_FPSCR_DN | 1);
            cpu.pc = bus.pc = 0x8C010000 + (rnd() & 0xFFFE);
            bus.op = uint32_t(row.value | (rnd() & ~row.mask & 0xFFFF));
            cpu.user = &bus;
            sh4_host_fpu_set(cpu.fpscr);
            bus.add(uint32_t(arch == 2 ? sh2_step(&cpu) : sh4_step(&cpu)));
            for (uint32_t x : cpu.r) bus.add(x);
            for (uint32_t x : cpu.rbank) bus.add(x);
            for (uint32_t x : cpu.fr) bus.add(x);
            for (uint32_t x : cpu.xf) bus.add(x);
            for (uint32_t x : {cpu.pc, cpu.pr, cpu.gbr, cpu.vbr, cpu.mach, cpu.macl, cpu.sr, cpu.t, uint32_t(cpu.cycles), cpu.fault,
                               cpu.ssr, cpu.spc, cpu.sgr, cpu.dbr, cpu.fpscr, cpu.fpul})
                bus.add(x);
        }
        if (write)
        {
            std::printf("{%d, \"%s\", 0x%08Xu},\n", arch, pattern, bus.hash);
            continue;
        }
        bool found = false;
        for (auto& g : golden)
            if (g.arch == arch && !std::strcmp(g.pattern, pattern)) found = g.hash == bus.hash;
        if (!found) std::printf("changed or new: %s\n", pattern);
        CHECK(found);
    }
}

// ---- SingleStepTests/sh4: a test is four instructions with everything they read and write.
// The file format is described by that project's transcode_json.py. The recordings are an
// emulator's results, not a console's; these are left out or adjusted on purpose:
//   - TRAPA, RTE, SLEEP: the recorder had no exceptions, and ran RTE's slot with the old SR (the
//     manual: with the new one)
//   - FPU instructions while SR.FD is set: the recorder ran them (the manual: an exception)
//   - SR with RB but not MD, and FPSCR's unused bits: the recorder drops RB and keeps the others
//   - div1 with one register for both operands (no use to a program), fcnvsd and fcnvds in single
//     precision mode (undefined): left out
//   - ftrc of a number too large: the recorder says 7FFFFF80, the manual 7FFFFFFF
struct Vector
{
    uint32_t size, state0[2], before[69], state1[2], after[69], cycles_head[3];
    struct { uint32_t actions, fetch_addr, fetch_val, write_addr, write_val[2], write_size, read_addr, read_val[2], read_size; } cycle[4];
    uint32_t ops_head[2], ops[5];
};
static_assert(sizeof(Vector) == 788);

struct VectorBus : Bus
{
    const Vector* v = nullptr;
    int bad = 0;                         // accesses the recording doesn't have
    uint32_t fetch(uint32_t a) override
    {
        const uint32_t k = (a - v->before[56]) / 2;
        return uint16_t(v->ops[k < 4 ? k : 4]);
    }
    uint32_t read(uint32_t a, int size) override
    {
        for (auto& c : v->cycle)
            if ((c.actions & 1) && a - c.read_addr < 8 && a - c.read_addr + size <= c.read_size)
                return c.read_val[(a - c.read_addr) / 4];
        bad++;
        return 0;
    }
    void write(uint32_t a, uint32_t value, int size) override
    {
        for (auto& c : v->cycle)
            if ((c.actions & 2) && a - c.write_addr < 8 && a - c.write_addr + size <= c.write_size)
            {
                const uint32_t want = c.write_val[(a - c.write_addr) / 4];
                if (value != (size == 4 ? want : want & ((1u << size * 8) - 1))) bad++;
                return;
            }
        bad++;
    }
};

static int Vectors(const std::string& folder)
{
    static const char* const names[] = {"PC", "GBR", "SR", "SSR", "SPC", "VBR", "SGR", "DBR", "MACL", "MACH", "PR", "FPSCR", "FPUL"};
    int files = 0, tests = 0, skipped = 0, exact = 0, nans = 0, close = 0, wrong = 0;
    for (auto& entry : std::filesystem::directory_iterator(folder))
    {
        const std::string name = entry.path().filename().string();
        if (name.size() < 9 || name.substr(name.size() - 9) != ".json.bin") continue;
        std::ifstream in(entry.path(), std::ios::binary);
        std::vector<char> data((std::istreambuf_iterator<char>(in)), {});
        files++;
        int file_nans = 0, file_close = 0, file_wrong = 0;
        std::string first;
        for (size_t at = 0; at + sizeof(Vector) <= data.size(); at += sizeof(Vector))
        {
            Vector v;
            std::memcpy(&v, data.data() + at, sizeof v);
            const uint16_t op = uint16_t(v.ops[1]), system = op & 0xF0FF;
            if (op == 0x002B || op == 0x001B || op >> 8 == 0xC3 || ((op & 0xF00F) == 0x3004 && (op >> 8 & 15) == (op >> 4 & 15)) ||
                (((op & 0xF1FF) == 0xF0AD || (op & 0xF1FF) == 0xF0BD) && !(v.before[67] & SH_FPSCR_PR)))
            {
                skipped++;
                continue;
            }
            const bool fpu = op >> 12 == 15 || system == 0x005A || system == 0x006A || system == 0x4052 || system == 0x4062 ||
                             system == 0x4056 || system == 0x4066 || system == 0x405A || system == 0x406A;
            VectorBus bus;
            bus.v = &v;
            ShCpu cpu{};
            auto fields = [&](auto&& f) {
                for (int i = 0; i < 16; i++) f(i, cpu.r[i], "R");
                for (int i = 0; i < 8; i++) f(16 + i, cpu.rbank[i], "R_");
                for (int i = 0; i < 16; i++) f(24 + i, cpu.xf[i], "XF"), f(40 + i, cpu.fr[i], "FR");
                uint32_t* const rest[] = {&cpu.pc, &cpu.gbr, &cpu.sr, &cpu.ssr, &cpu.spc, &cpu.vbr, &cpu.sgr, &cpu.dbr, &cpu.macl, &cpu.mach, &cpu.pr, &cpu.fpscr, &cpu.fpul};
                for (int i = 0; i < 13; i++) f(56 + i, *rest[i], names[i]);
            };
            fields([&](int i, uint32_t& x, const char*) { x = v.before[i]; });
            cpu.user = &bus;
            cpu.t = cpu.sr & 1, cpu.sr &= ~1u;
            if (fpu) cpu.sr &= ~SH_SR_FD;
            sh4_host_fpu_set(cpu.fpscr);
            for (int n = 0; n < 4 && !cpu.fault;) n += sh4_step(&cpu);
            cpu.sr |= cpu.t | (fpu ? v.before[58] & SH_SR_FD : 0);
            if (!(cpu.sr & SH_SR_MD)) cpu.sr &= ~SH_SR_RB;
            v.after[67] &= SH_FPSCR_MASK;
            if (system == 0xF03D && v.after[68] == 0x7FFFFF80) v.after[68] = 0x7FFFFFFF;
            int result = bus.bad || cpu.fault ? 3 : 0;     // 1 another NaN, 2 a float within 4 steps, 3 different
            std::string why = result ? "memory or fault" : "";
            fields([&](int i, uint32_t& x, const char* what) {
                const uint32_t want = v.after[i];
                if (x == want) return;
                const bool nan = (x & 0x7FFFFFFF) > 0x7F800000 && (want & 0x7FFFFFFF) > 0x7F800000;
                const bool near_by = i >= 24 && i < 56 && (nan || uint32_t(x - want + 4) <= 8);
                result = std::max(result, !near_by ? 3 : nan ? 1 : 2);
                char text[120];
                std::snprintf(text, sizeof text, " %s%d: %08X, recorded %08X;", what, i < 56 ? i % 8 + (i >= 24 ? ((i - 24) % 16) / 8 * 8 : i < 16 ? i / 8 * 8 : 0) : 0, x, want);
                if (!near_by) why += text;
            });
            tests++;
            exact += result == 0, nans += result == 1, close += result == 2, wrong += result == 3;
            file_nans += result == 1, file_close += result == 2, file_wrong += result == 3;
            if (result == 3 && first.empty()) first = why;
        }
        if (file_nans || file_close || file_wrong)
            std::printf("%-34s %3d another NaN, %3d close, %3d different%s\n", name.c_str(), file_nans, file_close, file_wrong, first.c_str());
    }
    std::printf("%d files, %d tests (%d more left out): %d exact, %d another NaN, %d floats within 4 steps, %d different\n", files, tests, skipped, exact, nans, close, wrong);
    return files && !wrong ? 0 : 1;
}

int main(int argc, char** argv)
{
    if (argc == 3 && std::string(argv[1]) == "--vectors") return Vectors(argv[2]);
    const bool write = argc == 2 && std::string(argv[1]) == "--golden";
    if (write)
        std::puts("// SPDX-License-Identifier: GPL-3.0-or-later\n"
                  "// GENERATED by superh_test --golden: {2 = SH-2, 4 = SH-4; opcode value/mask; hash of 64 random cases}");
    Everything(2, sh2_rows, write);
    Everything(4, sh4_rows, write);
    if (write) return 0;
    for (int arch : {2, 4}) Arithmetic(arch), MemoryAndBranches(arch);
    System();
    Float();
    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
