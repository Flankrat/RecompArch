// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_saturn_test: the Saturn family's parts, on programs we wrote (no game, no console file).
//
//   recomparch_saturn_test [rounds]
//
// SCU DSP (runtime/saturn/scu_dsp.*): single instructions against results worked out by hand; three
// small programs (tools/saturn_test/*.dsp) against results computed here in plain C++; the CPUs'
// ports; and every compiled program in the table in lockstep with the interpreter on random data and
// random time slices, all state compared after every slice. programs_aot.cpp is made from the .dsp
// files by tools/scu_dsp.py; tools/tests/test_scu_dsp.py checks that it is up to date, and builds
// this file again with random programs (SATURN_TEST_RANDOM: only the lockstep part).
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "saturn/scu_dsp.h"

namespace saturn {
extern const ScuDspProgram* const kScuDspPrograms[];
extern const unsigned kScuDspProgramCount;
}
using namespace saturn;

static int g_checks, g_failed;
static void Check(bool ok, const char* what, uint64_t got = 0, uint64_t want = 0)
{
    g_checks++;
    if (!ok && ++g_failed <= 20)
        printf("FAILED: %s (got %llx, expected %llx)\n", what, (unsigned long long)got, (unsigned long long)want);
}
static void Same(const char* what, uint64_t got, uint64_t want) { Check(got == want, what, got, want); }
#define EQ(got, want) Same(#got, uint64_t(got), uint64_t(want))

static uint64_t g_seed = 88172645463325252ull;
static uint32_t Random()
{
    g_seed ^= g_seed << 13;
    g_seed ^= g_seed >> 7;
    g_seed ^= g_seed << 17;
    return uint32_t(g_seed >> 16);
}

// A made-up console behind the DSP: 1 MB of work RAM; the other buses answer with a number made from
// the address, and every access goes into a running hash, so order and cost are compared too.
struct Console
{
    std::vector<uint8_t> ram = std::vector<uint8_t>(1 << 20);
    uint64_t log = 0;
    bool irq = false;
    void Log(uint64_t v) { log = (log ^ v) * 0x100000001b3ull; log ^= log >> 29; }
    uint32_t Get(uint32_t a) const
    {
        a &= 0xFFFFC;
        return uint32_t(ram[a]) << 24 | uint32_t(ram[a + 1]) << 16 | uint32_t(ram[a + 2]) << 8 | ram[a + 3];
    }
    void Put(uint32_t a, uint32_t v)
    {
        a &= 0xFFFFC;
        for (int i = 0; i < 4; i++) ram[a + i] = uint8_t(v >> (24 - 8 * i));
    }
};

static uint32_t Mix(uint32_t a) { a *= 0x9E3779B1u; return a ^ a >> 15; }

static ScuDspBus BusTo(Console& c)
{
    ScuDspBus b;
    b.user = &c;
    b.read32 = [](void* u, uint32_t a, int32_t* until) {
        Console& c = *static_cast<Console*>(u);
        if (a >= 0x06000000) return c.Get(a);
        c.Log(1); c.Log(a); *until -= 3 + int(a >> 8 & 7);
        return Mix(a);
    };
    b.write32 = [](void* u, uint32_t a, uint32_t v, int32_t* until) {
        Console& c = *static_cast<Console*>(u);
        if (a >= 0x06000000) return c.Put(a, v);
        c.Log(2); c.Log(a); c.Log(v); *until -= 2 + int(a >> 9 & 3);
    };
    b.read16 = [](void* u, uint32_t a, int32_t* until) {
        Console& c = *static_cast<Console*>(u);
        c.Log(3); c.Log(a); *until -= 1 + int(a >> 7 & 3);
        return uint16_t(Mix(a));
    };
    b.write16 = [](void* u, uint32_t a, uint16_t v, bool second, int32_t* until) {
        Console& c = *static_cast<Console*>(u);
        c.Log(4 + 8 * second); c.Log(a); c.Log(v); *until -= 1 + int(a >> 5 & 3);
    };
    b.end_irq = [](void* u, bool on) { static_cast<Console*>(u)->irq = on; };
    return b;
}

static void PowerOn(ScuDsp& d, Console& c)
{
    d.bus = BusTo(c);
    ScuDspReset(d, true);
}

static void Load(ScuDsp& d, const uint32_t* words, unsigned count)
{
    ScuDspWrite(d, 0x80, 1u << 15); // PC = 0
    for (unsigned i = 0; i < count; i++) ScuDspWrite(d, 0x84, words[i]);
}

static void Start(ScuDsp& d) { ScuDspWrite(d, 0x80, 1u << 16 | 1u << 15); }

static unsigned Finish(ScuDsp& d)
{
    unsigned time = 0;
    while (d.Running() && time < 1000000) { ScuDspRun(d, 16); time += 16; }
    Check(!d.Running(), "the program ends");
    return time;
}

// The first field that differs, or null.
static const char* Differs(const ScuDsp& a, const ScuDsp& b, const Console& ca, const Console& cb)
{
#define SAME(f) if (a.f != b.f) return #f;
    SAME(pc) SAME(next) SAME(next_slot) SAME(next_looped) SAME(ac) SAME(p) SAME(rx) SAME(ry) SAME(ra0) SAME(wa0)
    SAME(lop) SAME(top) SAME(ra) SAME(z) SAME(s) SAME(c) SAME(v) SAME(end) SAME(state) SAME(cycles) SAME(t0_until)
    SAME(pram_count)
#undef SAME
    if (memcmp(a.ct, b.ct, sizeof a.ct)) return "ct";
    if (memcmp(a.data, b.data, sizeof a.data)) return "data";
    if (memcmp(a.prog, b.prog, sizeof a.prog)) return "prog";
    if (ca.log != cb.log) return "bus accesses";
    if (ca.irq != cb.irq) return "interrupt";
    return ca.ram != cb.ram ? "work RAM" : nullptr;
}

static void Lockstep(int rounds)
{
    static ScuDsp a, b;
    uint64_t compiled = 0, handed_back = 0;
    for (unsigned p = 0; p < kScuDspProgramCount; p++)
        for (int r = 0; r < rounds; r++)
        {
            Console ca, cb;
            for (auto& x : ca.ram) x = uint8_t(Random());
            cb = ca;
            PowerOn(a, ca);
            PowerOn(b, cb);
            const ScuDspProgram& prog = *kScuDspPrograms[p];
            Load(a, prog.words, 256);
            Load(b, prog.words, 256);
            for (int i = 0; i < 256; i++)
            {
                const uint32_t v = Random() & 3 ? Random() : 0x7FFFFFFFu + (Random() & 3);
                ScuDspWrite(a, 0x8C, v);
                ScuDspWrite(b, 0x8C, v);
            }
            Start(a);
            Start(b);
            for (int slice = 0; slice < 200; slice++)
            {
                const int time = 1 + int(Random() % (Random() & 1 ? 8 : 150));
                a.active = nullptr; // the interpreter only
                ScuDspRun(a, time);
                ScuDspRun(b, time);
                if (const char* f = Differs(a, b, ca, cb))
                {
                    printf("%s, round %d, slice %d, PC %02x: ", prog.name, r, slice, b.pc);
                    Check(false, f);
                    return;
                }
                g_checks++;
                uint32_t control = 0;
                switch (Random() % 16)
                {
                case 0: control = 1u << 25; break;                          // pause
                case 1: case 2: control = 1u << 26; break;                  // go on
                case 3: control = 1u << 17; break;                          // stop, one step
                default: if (!a.Running() && !(a.state & ScuDsp::kPaused)) control = 1u << 16 | 1u << 15; break;
                }
                if (control)
                {
                    ScuDspWrite(a, 0x80, control);
                    ScuDspWrite(b, 0x80, control);
                }
            }
            compiled += b.n_compiled;
            handed_back += b.n_interpreted;
        }
    Check(compiled > 0, "compiled code ran");
    printf("lockstep: %u programs, %llu instructions compiled, %llu interpreted\n", kScuDspProgramCount,
           (unsigned long long)compiled, (unsigned long long)handed_back);
}

#ifndef SATURN_TEST_RANDOM

// One instruction, run by hand from a prepared state.
static ScuDsp g_one;
static Console g_console;
template <class Setup> static ScuDsp& One(uint32_t word, Setup setup)
{
    PowerOn(g_one, g_console);
    setup(g_one);
    scudsp::Step(g_one, word, g_one.next_looped);
    return g_one;
}

static void Instructions()
{
    auto ap = [](uint64_t a, uint64_t p) { return [=](ScuDsp& d) { d.ac = a; d.p = p; d.c = true; }; };
    // AND: flags only, carry cleared, A untouched without MOV ALU,A
    { auto& d = One(0x04000000, ap(0x1F0, 0x0FF)); EQ(d.ac, 0x1F0); EQ(d.c, 0); EQ(d.z, 0); EQ(d.cycles, -2); }
    { auto& d = One(0x04000000, ap(0xF00, 0x0FF)); EQ(d.z, 1); }
    // OR and the rest work on the low 32 bits; the upper 16 of A stay
    { auto& d = One(0x08040000, ap(0x123480000000ull, 1)); EQ(d.ac, 0x123480000001ull); EQ(d.s, 1); }
    // ADD: carry out, and overflow, which stays set until the CPU reads it
    { auto& d = One(0x10040000, ap(0xFFFFFFFF, 1)); EQ(d.ac, 0); EQ(d.c, 1); EQ(d.z, 1); EQ(d.v, 0); }
    { auto& d = One(0x10040000, ap(0x7FFFFFFF, 1)); EQ(d.ac, 0x80000000); EQ(d.v, 1); EQ(d.s, 1); EQ(d.c, 0);
      scudsp::Step(d, 0x04000000, false); EQ(d.v, 1); }
    { auto& d = One(0x14040000, ap(1, 2)); EQ(d.ac, 0xFFFFFFFF); EQ(d.c, 1); EQ(d.s, 1); }        // SUB borrows
    // AD2: 48 bits
    { auto& d = One(0x18040000, ap(0xFFFFFFFFull, 1)); EQ(d.ac & scudsp::kMask48, 0x100000000ull); EQ(d.c, 0); }
    { auto& d = One(0x18040000, ap(0xFFFFFFFFFFFFull, 1)); EQ(d.ac & scudsp::kMask48, 0); EQ(d.c, 1); EQ(d.z, 1); }
    { auto& d = One(0x18040000, ap(0x7FFFFFFFFFFFull, 1)); EQ(d.v, 1); EQ(d.s, 1); }
    // shifts: SR keeps the sign, RR/RL turn, RL8 turns by 8 with bit 24 as carry
    { auto& d = One(0x20040000, ap(0x80000001, 0)); EQ(d.ac, 0xC0000000); EQ(d.c, 1); }
    { auto& d = One(0x24040000, ap(0x00000001, 0)); EQ(d.ac, 0x80000000); EQ(d.c, 1); }
    { auto& d = One(0x28040000, ap(0x80000001, 0)); EQ(d.ac, 0x00000002); EQ(d.c, 1); }
    { auto& d = One(0x2C040000, ap(0x80000001, 0)); EQ(d.ac, 0x00000003); EQ(d.c, 1); }
    { auto& d = One(0x3C040000, ap(0x81234567, 0)); EQ(d.ac, 0x23456781); EQ(d.c, 1); }
    // the multiplier is signed, 32 x 32 to 48 bits
    { auto& d = One(0x01000000, [](ScuDsp& d) { d.rx = 0xFFFFFFFF; d.ry = 3; }); EQ(d.p & scudsp::kMask48, 0xFFFFFFFFFFFDull); }
    auto banks = [](ScuDsp& d) { for (int b = 0; b < 4; b++) { d.ct[b] = 63; d.data[b][63] = 0x100 + b; } };
    // X- and Y-bus read the same bank: its counter moves once, and wraps at 64
    { auto& d = One(0x02490000, banks); EQ(d.rx, 0x100); EQ(d.ry, 0x100); EQ(d.ct[0], 0); }
    // a bank read in this instruction can't be written in it
    { auto& d = One(0x02001005, banks); EQ(d.data[0][63], 0x100); EQ(d.ct[0], 63); }
    { auto& d = One(0x00003005, banks); EQ(d.data[0][63], 0x101); EQ(d.ct[0], 0); EQ(d.ct[1], 0); }  // MOV MC1,MC0
    { auto& d = One(0x00003004, banks); EQ(d.data[0][63], 0x100); EQ(d.ct[0], 63); }                 // MOV MC0,MC0
    // loading a counter wins over the read moving it on
    { auto& d = One(0x02601E09, banks); EQ(d.rx, 0x102); EQ(d.ct[2], 9); }
    { auto& d = One(0x0000340A, ap(0x123456789ABCull, 0)); EQ(d.rx, 0x12345678); }                   // ALH
    { auto& d = One(0x000015FD, ap(0, 0)); EQ(d.p & scudsp::kMask48, 0xFFFFFFFFFFFDull); }           // MOV #-3,PL
    { auto& d = One(0x8DFFFFFE, banks); EQ(d.data[3][63], 0xFFFFFFFE); EQ(d.ct[3], 0); }             // MVI #-2,MC3
    // conditions
    auto zero = [](ScuDsp& d) { d.z = true; };
    { auto& d = One(0x920FFFFE, zero); EQ(d.rx, 0); }                                                // NZ: no
    { auto& d = One(0x930FFFFE, zero); EQ(d.rx, 0xFFFFFFFE); }                                       // Z: yes
    auto busy = [](ScuDsp& d) { d.t0_until = -1000; };
    { auto& d = One(0x9347FFFE, busy); EQ(d.rx, 0xFFFFFFFE); }                                       // T0, a DMA runs: yes
    { auto& d = One(0x9247FFFE, busy); EQ(d.rx, 0); }                                                // NT0: no
    { auto& d = One(0x9347FFFE, zero); EQ(d.rx, 0); }                                                // T0, none runs: no
    { auto& d = One(0x9247FFFE, zero); EQ(d.rx, 0xFFFFFFFE); }                                       // NT0: yes
    auto at10 = [](ScuDsp& d) { d.pc = 0x11; d.prog[0x11] = 0x12345678; };
    // jumps change where the instruction AFTER the next comes from: the next is fetched already
    { auto& d = One(0xD0000020, at10); EQ(d.next, 0x12345678); EQ(d.next_slot, 0x11); EQ(d.pc, 0x20); }
    { auto& d = One(0xD3200020, at10); EQ(d.pc, 0x12); }                                             // C clear
    { auto& d = One(0xB0000040, at10); EQ(d.pc, 0x40); EQ(d.top, 0x11); }                            // MVI to PC
    auto loop = [](ScuDsp& d) { d.lop = 1; d.top = 7; d.pc = 0x11; };
    { auto& d = One(0xE0000000, loop); EQ(d.pc, 7); EQ(d.lop, 0); scudsp::Step(d, 0xE0000000, false);
      EQ(d.pc, 8); EQ(d.lop, 0xFFF); }                                                               // BTM
    { auto& d = One(0xE8000000, loop); EQ(d.next_looped, 1); }                                       // LPS
    { auto& d = One(0, [](ScuDsp& d) { d.next_looped = true; }); EQ(d.lop, 0xFFF); }                 // the repeat's end: 12 bits
    { auto& d = One(0xF8000000, loop); EQ(d.end, 1); EQ(g_console.irq, 1); EQ(d.Running(), 0); }     // ENDI
    { auto& d = One(0x40000000, ap(5, 6)); EQ(d.ac, 5); EQ(d.cycles, -2); }                          // undefined: time only
    // DMA: into a bank (address kept with H), out of one with the length from RAM, steps of 8
    g_console.Put(0x100, 0xCAFE0001); g_console.Put(0x104, 0xCAFE0002);
    { auto& d = One(0xC0014202, [](ScuDsp& d) { d.ra0 = 0x06000100 >> 2; });
      EQ(d.data[2][0], 0xCAFE0001); EQ(d.data[2][1], 0xCAFE0002); EQ(d.ct[2], 2); EQ(d.ra0, 0x06000100 >> 2);
      EQ(d.t0_until, -4); }                                                                          // 2 words, 2 cycles each
    { auto& d = One(0xC001B005, [](ScuDsp& d) { d.wa0 = 0x06000200 >> 2; d.data[1][0] = 2; d.data[0][0] = 0xA; d.data[0][1] = 0xB; });
      EQ(g_console.Get(0x200), 0xA); EQ(g_console.Get(0x208), 0xB); EQ(d.ct[1], 1); EQ(d.wa0, 0x06000210 >> 2); }
    { auto& d = One(0xC0015001, [](ScuDsp& d) { d.wa0 = 0x06000300 >> 2; d.data[0][0] = 0xC; });
      EQ(g_console.Get(0x300), 0xC); EQ(d.wa0, 0x06000300 >> 2); }                                   // H: address kept
    { auto& d = One(0xC0014202, [](ScuDsp& d) { d.ra0 = 0; }); EQ(d.data[2][0], 0); EQ(d.ct[2], 0); } // no bus there
}

static void Programs(bool compiled)
{
    static ScuDsp d;
    Console c;
    ScuDspSetPrograms(kScuDspPrograms, compiled ? kScuDspProgramCount : 0);
    { // matrix.dsp
        PowerOn(d, c);
        Load(d, kScuDspPrograms[0]->words, 256);
        int32_t m[12], v[4][3];
        for (auto& x : m) x = int32_t(Random()) >> 12;
        for (auto& row : v) for (auto& x : row) x = int32_t(Random()) >> 6;
        for (int i = 0; i < 12; i++) d.data[0][i] = uint32_t(m[i]);
        for (int i = 0; i < 48; i++) d.data[1][i] = i % 4 == 3 ? 0x10000 : uint32_t(v[i / 12][i % 4]);
        Start(d);
        const unsigned time = Finish(d);
        for (int i = 0; i < 12; i++)
        {
            const int32_t* r = m + i % 3 * 4;
            const int32_t* p = v[i / 3];
            const int64_t sum = int64_t(r[0]) * p[0] + int64_t(r[1]) * p[1] + int64_t(r[2]) * p[2] + int64_t(r[3]) * 0x10000;
            EQ(d.data[2][i], uint32_t(sum >> 16));
        }
        EQ(c.irq, true);
        EQ(d.n_interpreted + d.n_compiled, 1 + 4 + 4 * 20 + 1); // the empty first step, setup, 4 points, ENDI
        EQ(time, 176); // 86 instructions of 2 cycles, in slices of 16
        const uint32_t status = ScuDspRead(d, 0x80);
        EQ(status >> 18 & 1, 1); // ended
        EQ(status >> 16 & 1, 0); // not running
        EQ(c.irq, false);        // reading takes the interrupt back
        EQ(ScuDspRead(d, 0x80) >> 18 & 1, 0);
    }
    { // sum.dsp
        PowerOn(d, c);
        Load(d, kScuDspPrograms[1]->words, 256);
        uint32_t sum = 0;
        for (int i = 0; i < 16; i++) { const uint32_t x = Random(); sum += x; c.Put(0x10000 + i * 4, x); }
        Start(d);
        Finish(d);
        EQ(c.Get(0x14000), sum);
        // the CPU puts an ENDI over the first instruction: the old program mustn't run again
        c.Put(0x14000, 0);
        ScuDspWrite(d, 0x80, 1u << 15);
        ScuDspWrite(d, 0x84, 0xF8000000);
        Start(d);
        Finish(d);
        EQ(c.Get(0x14000), 0);
    }
    { // reload.dsp: once with new instructions
        PowerOn(d, c);
        Load(d, kScuDspPrograms[2]->words, 256);
        c.Put(0x10000, 0x00001034); // MOV #0x34,MC0
        c.Put(0x10004, 0x00001156); // MOV #0x56,MC1
        Start(d);
        Finish(d);
        EQ(d.data[0][0], 0x34);
        EQ(d.data[1][0], 0x56);
        Check(!compiled || !d.active, "changed instructions aren't run from old compiled code");
    }
    if (compiled) Check(d.n_compiled > 0, "compiled code ran");
}

static void Ports()
{
    static ScuDsp d;
    Console c;
    PowerOn(d, c);
    ScuDspWrite(d, 0x88, 0x7F);           // bank 1, word 63
    ScuDspWrite(d, 0x8C, 0x11111111);
    ScuDspWrite(d, 0x8C, 0x22222222);     // on into bank 2
    EQ(d.data[1][63], 0x11111111);
    EQ(d.data[2][0], 0x22222222);
    ScuDspWrite(d, 0x88, 0x7F);
    EQ(ScuDspRead(d, 0x8C), 0x11111111);
    EQ(ScuDspRead(d, 0x8C), 0x22222222);
    ScuDspWrite(d, 0x80, 1u << 16 | 1u << 15); // runs NOPs for ever
    ScuDspWrite(d, 0x8C, 5);              // while it runs the RAMs are closed to the CPUs
    EQ(ScuDspRead(d, 0x8C), 0xFFFFFFFF);
    EQ(ScuDspRead(d, 0x80) >> 16 & 1, 1);
    ScuDspRun(d, 1000);                   // saves up 64 cycles at most
    EQ(d.n_interpreted, 32);
    ScuDspWrite(d, 0x80, 1u << 25);       // pause
    ScuDspRun(d, 64);
    EQ(d.n_interpreted, 32);
    ScuDspWrite(d, 0x80, 1u << 26);
    ScuDspRun(d, 2);
    EQ(d.n_interpreted, 64);              // the paused time was saved up
}
#endif

int main(int argc, char** argv)
{
    const int rounds = argc > 1 ? atoi(argv[1]) : 40;
#ifndef SATURN_TEST_RANDOM
    Instructions();
    Ports();
    Programs(false);
    Programs(true);
#endif
    ScuDspSetPrograms(kScuDspPrograms, kScuDspProgramCount);
    Lockstep(rounds);
    printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed != 0;
}
