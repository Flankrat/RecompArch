// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_spc700_test: checks the SPC700, the processor of the SNES's sound side (tools/spc700,
// runtime/spc700).
//
//   recomparch_spc700_test                 0. every opcode against the results in expected.inc
//                                          1. arithmetic against plain numbers
//                                          2. recompiled code against the interpreter: same registers,
//                                             same memory, the same reads, writes and pauses in every cycle
//   recomparch_spc700_test <file.json>...  3. the interpreter against published one-instruction tests:
//                                             github.com/SingleStepTests/spc700 (MIT), folder v1. They
//                                             aren't part of the repository.
//   recomparch_spc700_test --expected      writes a new expected.inc (its head says when that is right)
#include "test_bus.h"

#include "spc700/spc700_blocks.h"
#include "spc700_interp.inc" // made by tools/spc700/gen_interp.py

#include "spc700_programs.inc" // made by tools/spc700_test/make_tests.py
#include "expected.inc"        // kept in the repository

struct Processor
{
    using Cpu = Spc700;
    using Block = Spc700Block;
    using Memory = TestMemory;
    static uint32_t Key(const Cpu& c) { return c.pc; }
    static bool Leave(const Cpu& c) { return c.stopped != 0; }
    static void Step(Cpu* c) { spc700_step(c); }
    static void Run(Cpu* c) { spc700_run(c); }
    static void Interrupts(Cpu&, uint32_t) {}
    static Cpu Random()
    {
        Cpu c = {};
        c.a = (uint8_t)Rnd(), c.x = (uint8_t)Rnd(), c.y = (uint8_t)Rnd(), c.sp = (uint8_t)Rnd(), c.pc = (uint16_t)Rnd();
        spc700_set_psw(&c, Rnd());
        return c;
    }
    static void Start(Cpu& c, uint32_t at, int) { c.pc = (uint16_t)at; }
    static Values List(const Cpu& c)
    {
        return {{"a", c.a}, {"x", c.x}, {"y", c.y}, {"sp", c.sp}, {"pc", c.pc}, {"psw", spc700_get_psw(&c)}, {"stopped", c.stopped}, {"cycles", c.cycles}};
    }
};

// ---- 0. every opcode against known results ----
// Recompiled code and interpreter come from one description, so they agree about a wrong one too. Here
// every opcode runs from random states; everything it leaves behind goes into one number.

static uint32_t ResultsOf(uint32_t op)
{
    static TestMemory bus(0x10000);
    CheckNumber sum;
    if (!bus.mem[0])
        for (uint32_t a = 0; a < 0x10000; a++)
            bus.mem[a] = (uint8_t)((a + 1) * 0x9E3779B97F4A7C15ull >> 40) | (a == 0);
    for (uint32_t round = 0; round < 96; round++)
    {
        Seed(op << 8 | round);
        Spc700 c = Processor::Random();
        c.user = &bus;
        if (round & 1) // small numbers
            c.x &= 3, c.y &= 3;
        if (round % 16 == 5)
            c.a = c.y = 1; // the last turn of a loop
        bus.Set(c.pc, op);
        bus.log.clear();
        spc700_step(&c);
        sum.Add(Processor::List(c), bus.log);
        bus.Restore();
    }
    return sum.sum;
}

static void TestExpected(bool print)
{
    for (uint32_t op = 0; op < 256; op++)
    {
        const uint32_t sum = ResultsOf(op);
        if (print)
            printf("0x%08X,%s", sum, op % 8 == 7 ? "\n" : " ");
        else if (sum != kExpected[op])
        {
            char t[80];
            snprintf(t, sizeof t, "opcode %02X does something else than before (expected.inc)", op);
            Fail(t);
        }
    }
}

// ---- 1. arithmetic ----

static void TestArithmetic()
{
    Spc700 c = {};
    for (uint32_t a = 0; a < 100; a++) // two-digit decimal numbers
        for (uint32_t b = 0; b < 100; b++)
        {
            const uint32_t ba = a / 10 << 4 | a % 10, bb = b / 10 << 4 | b % 10, w = (a + 100 - b) % 100;
            c.c = 0;
            c.a = (uint8_t)spc700_adc(&c, ba, bb);
            spc700_daa(&c);
            if (c.a != ((a + b) / 10 % 10 << 4 | (a + b) % 10) || c.c != (a + b > 99))
                Fail("DAA");
            c.c = 1;
            c.a = (uint8_t)spc700_sbc(&c, ba, bb);
            spc700_das(&c);
            if (c.a != (w / 10 << 4 | w % 10) || c.c != (a >= b))
                Fail("DAS");
        }
    for (uint32_t ya = 0; ya < 0x10000; ya += 7) // divisions whose result fits into nine bits
        for (uint32_t x = 1; x < 256; x += 3)
        {
            c.a = (uint8_t)ya, c.y = (uint8_t)(ya >> 8), c.x = (uint8_t)x;
            if (ya / x > 511)
                continue;
            spc700_div(&c);
            if (((uint32_t)c.v << 8 | c.a) != ya / x || c.y != ya % x)
                Fail("DIV");
        }
    for (uint32_t k = 0; k < 20000; k++)
    {
        const uint32_t x = Rnd() & 0xFFFF, y = Rnd() & 0xFFFF;
        const int sum = (int16_t)x + (int16_t)y, dif = (int16_t)x - (int16_t)y;
        if (spc700_addw(&c, x, y) != ((x + y) & 0xFFFF) || c.c != (x + y) >> 16 || c.v != (sum != (int16_t)sum) || c.z != (((x + y) & 0xFFFF) == 0))
            Fail("ADDW");
        if (spc700_subw(&c, x, y) != ((x - y) & 0xFFFF) || c.c != (x >= y) || c.v != (dif != (int16_t)dif) || c.n != ((x - y) >> 15 & 1))
            Fail("SUBW");
    }
    c.stopped = c.b = c.i = 1;
    spc700_reset(&c);
    if (c.stopped || spc700_get_psw(&c))
        Fail("reset");
}

// ---- 3. the published tests ----

static Spc700 ReadState(const Json& s)
{
    Spc700 c = {};
    c.a = (uint8_t)s.N("a"), c.x = (uint8_t)s.N("x"), c.y = (uint8_t)s.N("y"), c.sp = (uint8_t)s.N("sp"), c.pc = (uint16_t)s.N("pc");
    spc700_set_psw(&c, s.N("psw"));
    return c;
}

static void TestFile(const char* path)
{
    static TestMemory bus(0x10000);
    Json all;
    if (!LoadTests(path, all))
        return;
    uint32_t bad = 0;
    for (const Json& t : all.items)
    {
        const Json& cycles = t["cycles"];
        Spc700 c = ReadState(t["initial"]), want = ReadState(t["final"]);
        c.user = &bus;
        want.cycles = cycles.items.size();
        for (const Json& m : t["initial"]["ram"].items)
            bus.Set(m.At(0).N() & 0xFFFF, m.At(1).N());
        bus.log.clear();
        do // SLEEP and STOP are shown for seven cycles
            spc700_step(&c);
        while (c.stopped && c.cycles < want.cycles);
        want.stopped = c.stopped;
        std::string diff = Differences(Processor::List(c), Processor::List(want));
        for (const Json& m : t["final"]["ram"].items)
            if (bus.mem[m.At(0).N() & 0xFFFF] != m.At(1).N())
                diff += " memory";
        bool same = cycles.items.size() == bus.log.size();
        for (size_t i = 0; same && i < bus.log.size(); i++)
        {
            const Json& w = cycles.At(i);
            const BusAccess& g = bus.log[i];
            const char kind = w.At(2).text == "wait" ? 'i' : w.At(2).text == "read" ? 'r' : 'w';
            same = g.at == i && g.kind == kind && (kind == 'i' || (w.At(0).N() == g.addr && (w.At(1).null || (int)w.At(1).N() == g.data)));
        }
        if (!same)
            diff += " bus accesses";
        if (!diff.empty() && ++bad == 1)
            Fail(std::string(path) + ": " + t["name"].text + diff);
        bus.Restore();
    }
    printf("%s: %u tests, %u failed\n", path, (uint32_t)all.items.size(), bad);
}

int main(int argc, char** argv)
{
    if (argc == 2 && !strcmp(argv[1], "--expected"))
        return TestExpected(true), 0;
    for (int i = 1; i < argc; i++)
        TestFile(argv[i]);
    if (argc == 1)
    {
        TestExpected(false);
        TestArithmetic();
        CompareRecompiled<Processor>(programs, 0x10000, 24);
    }
    printf(g_failed ? "%d FAILED\n" : "all SPC700 tests passed\n", g_failed);
    return g_failed ? 1 : 0;
}
