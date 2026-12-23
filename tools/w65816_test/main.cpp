// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_w65816_test: checks the 65816, the main processor of the SNES (tools/w65816, runtime/w65816).
//
//   recomparch_w65816_test                 0. every opcode in every mode against the results in expected.inc
//                                          1. arithmetic against plain numbers; interrupts, WAI, reset
//                                          2. recompiled code against the interpreter: same registers,
//                                             same memory, the same reads, writes and pauses in every cycle
//   recomparch_w65816_test <file.json>...  3. the interpreter against published one-instruction tests:
//                                             github.com/SingleStepTests/65816 (MIT), folder v1. They
//                                             aren't part of the repository.
//   recomparch_w65816_test --expected      writes a new expected.inc (its head says when that is right)
#define W65816_IMPLEMENT
#include "test_bus.h"

#include "w65816/w65816_blocks.h"
#include "w65816_interp.inc" // made by tools/w65816/gen_interp.py

#include "w65816_programs.inc" // made by tools/w65816_test/make_tests.py
#include "expected.inc"        // kept in the repository

struct Processor
{
    using Cpu = W65816;
    using Block = W65816Block;
    using Memory = TestBus;
    static uint32_t Key(const Cpu& c) { return W65816_KEY(&c); }
    static bool Leave(const Cpu& c) { return c.take || c.waiting || c.stopped; }
    static void Step(Cpu* c) { w65816_step(c); }
    static void Run(Cpu* c) { w65816_run(c); }
    static void Interrupts(Cpu& c, uint32_t what)
    {
        TestBus* b = tb(&c);
        if (what % 16 == 0)
            b->irq_at = c.cycles + (what >> 8) % 20, b->irq_end = b->irq_at + 1 + (what >> 16) % 20;
        if (what % 16 == 1)
            b->nmi_at = c.cycles + (what >> 8) % 20;
    }
    static Cpu Random(uint32_t mode)
    {
        Cpu c = {};
        for (uint16_t* r : {&c.a, &c.x, &c.y, &c.s, &c.d, &c.pc})
            *r = (uint16_t)Rnd();
        c.pb = (uint8_t)Rnd(), c.db = (uint8_t)Rnd();
        c.e = mode >> 2;
        w65816_set_p(&c, (Rnd() & ~0x30u) | (mode & 3) << 4);
        return c;
    }
    static Cpu Random() { return Random(3); }
    static void Start(Cpu& c, uint32_t at, int round)
    {
        const uint32_t mode = at >> 24;
        c.e = mode >> 2;
        if (!(mode & 1)) // Random() made them narrow
            c.x = (uint16_t)Rnd(), c.y = (uint16_t)Rnd();
        w65816_set_p(&c, (w65816_get_p(&c) & ~0x30u) | (mode & 3) << 4);
        c.pb = (uint8_t)(at >> 16), c.pc = (uint16_t)at;
        if (round % 4 == 3) // now and then it writes over itself
            c.db = c.pb, c.x &= 0x7F, c.y &= 0x7F;
        if (round % 3)
            c.a &= 15; // short block moves
        if (round % 5 == 0)
            c.d &= 0xFF00;
    }
    static Values List(const Cpu& c)
    {
        return {{"a", c.a}, {"x", c.x}, {"y", c.y}, {"s", c.s}, {"d", c.d}, {"pc", c.pc}, {"pb", c.pb}, {"db", c.db}, {"p", w65816_get_p(&c)},
                {"e", c.e}, {"waiting", c.waiting}, {"stopped", c.stopped}, {"take", c.take}, {"nmi", c.nmi_pending}, {"cycles", c.cycles}};
    }
};

// ---- 0. every opcode against known results ----
// Recompiled code and interpreter come from one description, so they agree about a wrong one too. Here every
// opcode runs in every mode from random states, sometimes with an interrupt behind it; everything it leaves
// behind goes into one number per mode and four opcodes.

static uint32_t ResultsOf(uint32_t mode, uint32_t group)
{
    static TestBus bus(0x1000000);
    static bool filled = false;
    CheckNumber sum;
    for (uint32_t a = 0; !filled && a < 0x1000000; a += 8)
    {
        const uint64_t v = (a + 1) * 0x9E3779B97F4A7C15ull;
        for (int k = 0; k < 8; k++)
            bus.mem[a + k] = (uint8_t)(v >> 8 * k);
    }
    filled = true;
    for (uint32_t op = group * 4; op < group * 4 + 4; op++)
        for (uint32_t round = 0; round < 64; round++)
        {
            Seed(mode << 16 | op << 8 | round);
            W65816 c = Processor::Random(mode);
            c.user = &bus;
            if (round & 1)
                c.d &= 0xFF00;
            if (round % 4 == 2)
                c.x &= 0xFF, c.y &= 0xFF;
            if (round % 8 == 4)
                c.a &= 1; // the end of a block move
            if (round % 16 == 9) // the ends of banks
                c.x = c.y = c.x8 ? 0xFF : 0xFFFF;
            if (round % 16 == 10)
                c.pc = (uint16_t)(0xFFFC + Rnd() % 4);
            if (round % 16 == 11 && !c.e)
                c.s = (uint16_t)(Rnd() % 4 - 2);
            bus.irq_at = round >= 48 ? 0 : ~0ull;
            bus.nmi_at = round % 16 == 15 ? 1 : ~0ull;
            bus.Set((uint32_t)c.pb << 16 | c.pc, op);
            bus.log.clear();
            w65816_step(&c);
            sum.Add(bus.looked);
            for (int k = 0; k < 3 && round >= 48; k++)
                if (c.take || c.waiting || c.stopped)
                    w65816_step(&c);
            sum.Add(Processor::List(c), bus.log);
            bus.Restore();
        }
    return sum.sum;
}

static void TestExpected(bool print)
{
    for (uint32_t k = 0; k < 5 * 64; k++)
    {
        const uint32_t mode = k / 64 == 4 ? 7 : k / 64, sum = ResultsOf(mode, k % 64);
        if (print)
            printf("0x%08X,%s", sum, k % 8 == 7 ? "\n" : " ");
        else if (sum != kExpected[k])
        {
            char t[96];
            snprintf(t, sizeof t, "opcodes %02X to %02X in mode %u do something else than before (expected.inc)", k % 64 * 4, k % 64 * 4 + 3, mode);
            Fail(t);
        }
    }
}

// ---- 1. arithmetic, interrupts ----

static uint32_t Decimal(uint32_t v, int digits)
{
    uint32_t r = 0;
    for (int k = 0; k < digits; k++, v /= 10)
        r |= v % 10 << 4 * k;
    return r;
}

static void TestArithmetic()
{
    W65816 c = {};
    for (uint32_t k = 0; k < 60000; k++)
    {
        const uint32_t bits = k & 1 ? 8 : 16, in = Rnd() & 1, mask = (1u << bits) - 1, x = Rnd() & mask, y = Rnd() & mask;
        const int sx = bits == 8 ? (int8_t)x : (int16_t)x, sy = bits == 8 ? (int8_t)y : (int16_t)y, half = 1 << (bits - 1);
        int s = sx + sy + (int)in;
        c.dec = 0, c.c = (uint8_t)in;
        uint32_t r = w65816_adc(&c, x, y, bits);
        if (r != ((x + y + in) & mask) || c.c != (x + y + in) >> bits || c.v != (s < -half || s >= half) || c.n != r >> (bits - 1) || c.z != !r)
            Fail("ADC");
        s = sx - sy - 1 + (int)in;
        c.c = (uint8_t)in;
        r = w65816_sbc(&c, x, y, bits);
        if (r != ((x - y - 1 + in) & mask) || c.c != (x >= y + 1 - in) || c.v != (s < -half || s >= half))
            Fail("SBC");
        const int digits = (int)bits / 4;
        const uint32_t all = bits == 8 ? 100 : 10000, dx = Rnd() % all, dy = Rnd() % all;
        c.dec = 1, c.c = (uint8_t)in;
        if (w65816_adc(&c, Decimal(dx, digits), Decimal(dy, digits), bits) != Decimal((dx + dy + in) % all, digits) || c.c != (dx + dy + in >= all))
            Fail("decimal ADC");
        c.c = (uint8_t)in;
        if (w65816_sbc(&c, Decimal(dx, digits), Decimal(dy, digits), bits) != Decimal((dx + all - dy - 1 + in) % all, digits) || c.c != (dx >= dy + 1 - in))
            Fail("decimal SBC");
    }
}

static void TestInterrupts()
{
    static TestBus bus(0x1000000);
    auto check = [](bool ok, const char* what) { ok ? (void)0 : Fail(what); };
    auto put = [](uint32_t a, std::vector<uint8_t> bytes) {
        for (uint8_t b : bytes)
            bus.mem[a++] = b;
    };
    put(0xFFEA, {0x00, 0x30}), put(0xFFEE, {0x00, 0x40}), put(0xFFFA, {0x00, 0x50}), put(0xFFFC, {0x00, 0x80}), put(0xFFFE, {0x00, 0x60});
    put(0x4000, {0x40}); // RTI
    auto fresh = [](uint32_t at, std::initializer_list<uint8_t> program) {
        W65816 c = {};
        c.user = &bus;
        c.s = 0x1FF, c.m8 = c.x8 = 1;
        c.pb = (uint8_t)(at >> 16), c.pc = (uint16_t)at;
        for (uint8_t b : program)
            bus.mem[at++] = b;
        bus.irq_at = bus.irq_end = bus.nmi_at = ~0ull;
        return c;
    };
    W65816 c = fresh(0x128000, {0x58, 0xEA, 0xEA, 0x78, 0xEA}); // CLI NOP NOP SEI NOP, IRQ on all the time
    c.i = 1, c.dec = 1, bus.irq_at = 0;
    w65816_step(&c);
    check(!c.take, "an IRQ right behind CLI");
    w65816_step(&c), w65816_step(&c);
    check(c.pc == 0x4000 && c.pb == 0 && c.i && !c.dec && c.cycles == 12 && c.s == 0x1FB, "the IRQ behind the instruction after CLI");
    check(bus.mem[0x1FF] == 0x12 && bus.mem[0x1FE] == 0x80 && bus.mem[0x1FD] == 2 && bus.mem[0x1FC] == 0x38, "what an IRQ leaves on the stack");
    w65816_step(&c);
    check(c.pc == 0x8002 && c.pb == 0x12 && !c.i && c.dec && c.take && c.cycles == 19, "RTI: the IRQ comes again at once");

    c = fresh(0x8000, {0x78, 0xEA}); // SEI with an IRQ waiting: it is still taken
    bus.irq_at = 0;
    w65816_step(&c), w65816_step(&c);
    check(c.pc == 0x4000 && bus.mem[0x1FC] == 0x34, "an IRQ behind SEI");

    c = fresh(0x8000, {0xEA, 0xEA}); // it comes too late for the first NOP's last cycle
    bus.irq_at = 2;
    w65816_step(&c), w65816_step(&c);
    check(c.pc == 0x8002 && c.take, "an IRQ in an instruction's last cycle");

    c = fresh(0x8000, {0xEA}); // emulation: no bank on the stack, B clear, other vectors; NMI before IRQ
    c.e = 1, c.s = 0x101, bus.irq_at = 0, bus.nmi_at = 0;
    w65816_step(&c), w65816_step(&c);
    check(c.pc == 0x5000 && c.s == 0x1FE && !(bus.mem[0x1FF] & 0x10) && c.cycles == 9 && !c.take && !c.nmi_pending, "NMI in emulation");
    c = fresh(0x8000, {0x00, 0x77}); // BRK there: B set, IRQ's vector
    c.e = 1;
    w65816_step(&c);
    check(c.pc == 0x6000 && (bus.mem[0x1FD] & 0x10) && bus.mem[0x1FE] == 2, "BRK in emulation");

    for (int masked = 0; masked < 2; masked++) // WAI: wakes in any case; with I set it just goes on
    {
        c = fresh(0x8000, {0xCB, 0xEA});
        c.i = (uint8_t)masked, bus.irq_at = 100;
        c.limit = 50;
        w65816_run(&c);
        check(c.waiting && c.cycles == 50 && c.pc == 0x8001, "WAI sleeps");
        for (int k = 0; c.waiting && k < 200; k++) // (a limit: a fault here must not run for ever)
            w65816_step(&c);
        check(c.cycles == 102, "WAI wakes, and takes one cycle more");
        w65816_step(&c);
        check(c.pc == (masked ? 0x8002 : 0x4000), "behind WAI");
    }
    c = fresh(0x8000, {0xCB});
    c.i = 1, bus.irq_at = 0;
    w65816_step(&c), w65816_step(&c), w65816_step(&c);
    check(!c.waiting && c.cycles == 3, "WAI with an interrupt already there takes three cycles");

    c = fresh(0x8000, {0xDB}); // STP
    bus.nmi_at = 0;
    c.limit = 500;
    w65816_run(&c);
    check(c.stopped && c.cycles == 500, "STP");
    c.d = 0x1234, c.db = 5, c.m8 = c.x8 = 0, c.x = 0x5678, c.s = 0x4567, c.dec = 1;
    w65816_reset(&c);
    check(!c.stopped && c.pc == 0x8000 && c.e && c.m8 && c.x8 && c.x == 0x78 && c.s == 0x167 && c.i && !c.dec && !c.d && !c.db && !c.take, "reset");
}

// PEI reads two bytes of bank 0: behind its last one comes its first.
static void TestPei()
{
    static TestBus bus(0x1000000);
    bus.mem[0xFFFF] = 0x34, bus.mem[0] = 0x12, bus.mem[0x10000] = 0x99;
    bus.mem[0x128000] = 0xD4;
    for (int e = 0; e < 2; e++)
        for (uint32_t off : {0x00u, 0x7Fu, 0xFFu})
        {
            W65816 c = {};
            c.user = &bus;
            c.e = (uint8_t)e, c.m8 = c.x8 = 1, c.s = 0x1FF, c.d = (uint16_t)(0xFFFF - off), c.pb = 0x12, c.pc = 0x8000;
            bus.mem[0x128001] = (uint8_t)off, bus.mem[0x1FF] = bus.mem[0x1FE] = 0;
            w65816_step(&c);
            if (bus.mem[0x1FF] != 0x12 || bus.mem[0x1FE] != 0x34 || c.s != 0x1FD || c.pc != 0x8002)
                Fail("PEI at the end of bank 0");
        }
}

// LDA (d,X) with the pointer's first byte at the end of a page: in emulation the second one comes from that page's beginning.
static void TestPointerOverPage()
{
    static TestBus bus(0x10000);
    bus.mem[0x8000] = 0xA1, bus.mem[0x8001] = 0xF7;
    bus.mem[0x2FF] = 0x34, bus.mem[0x200] = 0x12, bus.mem[0x300] = 0x56, bus.mem[0x1234] = 1, bus.mem[0x5634] = 2;
    const struct { uint8_t e; uint16_t d, x; uint8_t want; } cases[] = {{1, 0x11A, 0xEE, 1}, {1, 0x200, 0x08, 1}, {0, 0x11A, 0xEE, 2}, {0, 0x200, 0x08, 2}};
    for (const auto& k : cases)
    {
        W65816 c = {};
        c.user = &bus;
        c.e = k.e, c.m8 = c.x8 = 1, c.s = 0x1FF, c.d = k.d, c.x = k.x, c.pc = 0x8000;
        w65816_step(&c);
        if (c.a != k.want || c.cycles != 6u + ((k.d & 0xFF) != 0))
            Fail("(d,X) over a page's end");
    }
}

// An interrupt seen in the last cycle of an instruction without an operand turns that cycle into a read of the next
// instruction's first byte. XBA has two pauses, and they stay pauses.
static void TestReadBeforeInterrupt()
{
    static TestBus bus(0x1000000);
    for (uint32_t op : {0xEAu, 0xE8u, 0xAAu, 0x0Au, 0x18u, 0xFBu, 0xEBu})
        for (int irq = 0; irq < 2; irq++)
        {
            W65816 c = {};
            c.user = &bus;
            c.m8 = c.x8 = 1, c.s = 0x1FF, c.pb = 0x12, c.pc = 0xFFFF;
            bus.mem[0x12FFFF] = (uint8_t)op;
            bus.irq_at = irq ? 0 : ~0ull;
            bus.log.clear();
            w65816_step(&c);
            const BusAccess& last = bus.log.back();
            const bool read = irq && op != 0xEB;
            if (c.take != irq || last.kind != (read ? 'r' : 'i') || (read && last.addr != 0x120000))
                Fail("the cycle before an interrupt");
        }
}

// WDM is two bytes and two cycles in every mode (a wide accumulator doesn't make it three), and its second cycle reads
// that byte, also when an interrupt is seen: bsnes and MesenCE. The published tests pause there, so it is checked here.
static void TestWdm()
{
    static TestBus bus(0x1000000);
    bus.mem[0x128000] = 0x42, bus.mem[0x128001] = 0x99;
    for (int m8 = 0; m8 < 2; m8++)
        for (int irq = 0; irq < 2; irq++)
        {
            W65816 c = {};
            c.user = &bus;
            c.m8 = (uint8_t)m8, c.x8 = 1, c.s = 0x1FF, c.pb = 0x12, c.pc = 0x8000;
            bus.irq_at = irq ? 0 : ~0ull;
            bus.log.clear();
            w65816_step(&c);
            const bool reads = bus.log.size() == 2 && bus.log[0].kind == 'r' && bus.log[0].addr == 0x128000 && bus.log[1].kind == 'r' && bus.log[1].addr == 0x128001;
            if (!reads || c.pc != 0x8002 || c.cycles != 2 || c.take != irq)
                Fail("WDM: two bytes, two cycles, its second byte read");
        }
}

// ---- 3. the published tests ----

// They take a pointer of (d,X) in emulation from two pages if D isn't at a page's beginning. bsnes, MesenCE and
// github.com/gilyon/snes-tests say one page (see TestPointerOverPage): those few cases aren't compared, but counted.
static bool Disputed(const Json& s, const TestBus& bus)
{
    const uint32_t pc = s.N("pc"), bank = s.N("pbr") << 16, d = s.N("d");
    return s.N("e") && (d & 0xFF) && (bus.mem[bank | pc] & 0x1F) == 1 && ((d + bus.mem[bank | ((pc + 1) & 0xFFFF)] + s.N("x")) & 0xFF) == 0xFF;
}

static W65816 ReadState(const Json& s)
{
    W65816 c = {};
    c.a = (uint16_t)s.N("a"), c.x = (uint16_t)s.N("x"), c.y = (uint16_t)s.N("y"), c.s = (uint16_t)s.N("s"), c.d = (uint16_t)s.N("d");
    c.pc = (uint16_t)s.N("pc"), c.pb = (uint8_t)s.N("pbr"), c.db = (uint8_t)s.N("dbr"), c.e = (uint8_t)s.N("e");
    w65816_set_p(&c, s.N("p"));
    return c;
}

static void TestFile(const char* path)
{
    static TestBus bus(0x1000000);
    Json all;
    if (!LoadTests(path, all))
        return;
    uint32_t bad = 0, disputed = 0;
    for (const Json& t : all.items)
    {
        const Json& cycles = t["cycles"];
        W65816 c = ReadState(t["initial"]), want = ReadState(t["final"]);
        c.user = &bus;
        const uint16_t start = c.pc;
        want.cycles = cycles.items.size();
        for (const Json& m : t["initial"]["ram"].items)
            bus.Set(m.At(0).N() & 0xFFFFFF, m.At(1).N());
        if (Disputed(t["initial"], bus))
        {
            disputed++;
            bus.Restore();
            continue;
        }
        bus.log.clear();
        bool moves;
        do // block moves are shown to their end, WAI and STP for four cycles
        {
            w65816_step(&c);
            moves = cycles.items.size() > 8 && c.pc == start;
        } while ((moves || c.waiting || c.stopped) && c.cycles < want.cycles);
        want.waiting = c.waiting, want.stopped = c.stopped;
        std::string diff = Differences(Processor::List(c), Processor::List(want));
        if (bus.looked != c.cycles - 1 && !c.waiting && !c.stopped)
            diff += " looked for interrupts in the wrong cycle";
        for (const Json& m : t["final"]["ram"].items)
            if (bus.mem[m.At(0).N() & 0xFFFFFF] != m.At(1).N())
                diff += " memory";
        bool same = cycles.items.size() == bus.log.size();
        for (size_t i = 0; same && i < bus.log.size(); i++)
        {
            const Json& w = cycles.At(i);
            const BusAccess& g = bus.log[i];
            const std::string& pins = w.At(2).text; // d p v: an access, if one of them is on; then r or w
            if (i == 1 && bus.log[0].data == 0x42)
                continue; // WDM: they pause where bsnes and MesenCE read its second byte
            const bool access = pins.size() == 8 && (pins[0] == 'd' || pins[1] == 'p' || pins[2] == 'v');
            const char kind = !access ? 'i' : pins[3] == 'r' ? 'r' : 'w';
            same = g.at == i && g.kind == kind && (!access || (w.At(0).N() == g.addr && (w.At(1).null || (int)w.At(1).N() == g.data)));
        }
        if (!same)
            diff += " bus accesses";
        if (!diff.empty() && ++bad == 1)
            Fail(std::string(path) + ": " + t["name"].text + diff);
        bus.Restore();
    }
    printf("%s: %u tests, %u failed, %u left out (Disputed)\n", path, (uint32_t)all.items.size(), bad, disputed);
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
        TestInterrupts();
        TestPei();
        TestPointerOverPage();
        TestReadBeforeInterrupt();
        TestWdm();
        CompareRecompiled<Processor>(programs, 0x1000000, 24);
    }
    printf(g_failed ? "%d FAILED\n" : "all 65816 tests passed\n", g_failed);
    return g_failed ? 1 : 0;
}
