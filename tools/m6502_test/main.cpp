// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_m6502_test: checks the NES's 6502 (tools/m6502, tools/cpu8, runtime/m6502).
//
//   recomparch_m6502_test                 0. every opcode against the results in expected.inc
//                                         1. interrupts and reset, moment by moment, against what the
//                                            NESdev wiki ("CPU interrupts") says
//                                         2. recompiled code against the interpreter: same registers,
//                                            same memory, the same bus accesses at the same moments
//   recomparch_m6502_test <file.json>...  3. the interpreter against published one-instruction tests:
//                                            github.com/SingleStepTests/65x02 (MIT), folder
//                                            nes6502/v1. They aren't part of the repository.
//   recomparch_m6502_test --expected      writes a new expected.inc. Only right after 3. has passed
//                                         for every file: these numbers are what CI knows of it.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#define M6502_IMPLEMENT
#include "test_bus.h"
#include "m6502/m6502_blocks.h"
#include "m6502_interp.inc" // made by tools/m6502/gen_interp.py

#include "../cpu8/test_json.h"

struct TestProgram
{
    uint32_t base;
    const uint8_t* bytes;
    uint32_t size;
    const uint16_t* starts;
    uint32_t start_count;
    const M6502Block* blocks;
    uint32_t block_count;
};
#include "m6502_programs.inc" // made by tools/m6502_test/make_tests.py
#include "expected.inc"       // kept in the repository

static int g_failed = 0;

static void Fail(const std::string& what)
{
    if (++g_failed <= 20)
        printf("FAILED: %s\n", what.c_str());
}

static uint64_t g_rng = 1;
static uint32_t Rnd()
{
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 7;
    g_rng ^= g_rng << 17;
    return (uint32_t)(g_rng >> 16);
}

static const uint64_t kNever = ~0ull;

static std::string Differences(const M6502& x, const M6502& y)
{
    std::string s;
    auto check = [&s](const char* name, uint32_t a, uint32_t b) {
        char t[64];
        snprintf(t, sizeof t, " %s %X/%X", name, a, b);
        if (a != b)
            s += t;
    };
#define SAME(r) check(#r, x.r, y.r)
    SAME(a), SAME(x), SAME(y), SAME(s), SAME(pc), SAME(lines), SAME(interrupt), SAME(jammed);
#undef SAME
    check("p", m6502_p(&x), m6502_p(&y));
    if (x.cycles != y.cycles)
        check("cycles", (uint32_t)x.cycles, (uint32_t)y.cycles);
    return s;
}

static M6502 RandomState(TestBus* bus)
{
    M6502 c = {};
    for (uint8_t* r : {&c.a, &c.x, &c.y, &c.s})
        *r = (uint8_t)Rnd();
    m6502_set_p(&c, Rnd());
    c.user = bus;
    return c;
}

// ---- 0. every opcode against known results ----
// Recompiled code and interpreter come from one description, so they agree about a wrong one too.
// Here every opcode runs from random states, in half of them with interrupts at random moments, and
// everything it leaves behind goes into one number.

static uint32_t ResultsOf(uint32_t op)
{
    static TestBus bus;
    uint32_t sum = 2166136261u;
    auto add = [&sum](uint64_t v) {
        for (int i = 0; i < 8; i++, v >>= 8)
            sum = (sum ^ (uint8_t)v) * 16777619u;
    };
    for (uint32_t round = 0; round < 96; round++)
    {
        g_rng = (op << 8 | round) * 0x9E3779B97F4A7C15ull | 1;
        Rnd();
        M6502 c = RandomState(&bus);
        for (uint32_t a = 0; a < 0x10000; a += 8)
        {
            const uint64_t v = (a + 1 + round) * 0x9E3779B97F4A7C15ull;
            memcpy(bus.mem + a, &v, 8);
        }
        if (round % 8 == 7) // small and large numbers in A
            c.a = (uint8_t)(0xFF + Rnd() % 3);
        c.pc = (uint16_t)Rnd();
        bus.mem[c.pc] = (uint8_t)op;
        bus.count = 0;
        bus.irq_from = round & 1 ? Rnd() % 8 : kNever, bus.irq_to = bus.irq_from + Rnd() % 8;
        bus.nmi_at = round % 6 == 5 ? Rnd() % 9 : kNever;
        bus.stop_at = round % 5 == 4 ? Rnd() % 9 : kNever;
        for (int k = 0; k < 2; k++)
        {
            m6502_step(&c);
            for (uint32_t v : {(uint32_t)c.a, (uint32_t)c.x, (uint32_t)c.y, (uint32_t)c.s, m6502_p(&c), (uint32_t)c.pc, (uint32_t)c.lines,
                               (uint32_t)c.interrupt, (uint32_t)c.jammed})
                add(v);
        }
        add(c.cycles);
        for (uint32_t i = 0; i < bus.count; i++)
            add(bus.log[i].at << 32 | (uint32_t)bus.log[i].addr << 16 | bus.log[i].data << 8 | (uint8_t)bus.log[i].kind);
    }
    return sum;
}

static void TestExpected(bool print)
{
    if (print)
        printf("/* SPDX-License-Identifier: GPL-3.0-or-later */\n"
               "/* Made by recomparch_m6502_test --expected: a check number of what every opcode does. */\n"
               "static const uint32_t kExpected[256] = {\n");
    for (uint32_t op = 0; op < 256; op++)
    {
        const uint32_t sum = ResultsOf(op);
        if (print)
            printf("0x%08X,%s", sum, op % 8 == 7 ? "\n" : " ");
        else if (sum != kExpected[op])
        {
            char t[96];
            snprintf(t, sizeof t, "opcode %02X does something else than before (expected.inc)", op);
            Fail(t);
        }
    }
    if (print)
        printf("};\n");
}

// ---- 1. interrupts and reset ----

static TestBus g_bus;

// A little program at 0400; IRQ goes to 0500, NMI to 0600, reset to 0700; all full of NOPs.
static M6502 Start(std::initializer_list<uint8_t> program)
{
    memset(g_bus.mem, 0xEA, sizeof g_bus.mem);
    uint32_t at = 0x400;
    for (uint8_t v : program)
        g_bus.mem[at++] = v;
    const uint8_t vectors[6] = {0x00, 0x06, 0x00, 0x07, 0x00, 0x05};
    memcpy(g_bus.mem + 0xFFFA, vectors, 6);
    g_bus.count = 0;
    g_bus.irq_from = g_bus.irq_to = g_bus.nmi_at = g_bus.stop_at = kNever;
    M6502 c = {};
    c.user = &g_bus;
    c.s = 0xFD, c.pc = 0x400;
    m6502_set_p(&c, 0);
    return c;
}

// The program runs until its first interrupt; the answer: the return address on the stack, or 0
static uint32_t ReturnsTo(M6502& c)
{
    for (int k = 0; k < 6; k++)
    {
        if (c.interrupt)
        {
            m6502_step(&c);
            return g_bus.mem[0x100 + (uint8_t)(c.s + 2)] | g_bus.mem[0x100 + (uint8_t)(c.s + 3)] << 8;
        }
        m6502_step(&c);
    }
    return 0;
}

static void Expect(const char* what, uint32_t got, uint32_t want)
{
    char t[160];
    snprintf(t, sizeof t, "%s: %X instead of %X", what, got, want);
    if (got != want)
        Fail(t);
}

static void TestInterrupts()
{
    struct
    {
        const char* what;
        std::initializer_list<uint8_t> program;
        uint32_t p;    // the flags it starts with
        uint64_t from; // somebody asks from the end of this cycle on
        uint32_t to;   // where the interrupt returns
    } const kCases[] = {
        // NOP: cycles 0 1, 2 3, ...
        {"IRQ at the end of a NOP's first cycle", {}, 0, 0, 0x401},
        {"IRQ at the end of a NOP's last cycle", {}, 0, 1, 0x402},
        {"IRQ while the I flag is set", {}, 4, 0, 0},
        {"IRQ waiting at CLI: one more instruction runs", {0x58}, 4, 0, 0x402},
        {"IRQ waiting at SEI: still taken", {0x78}, 0, 0, 0x401},
        {"IRQ waiting at PLP that allows it: one more instruction", {0x28}, 4, 0, 0x402},
        // LDA $EAEA: cycles 0 to 3
        {"IRQ at the end of the last cycle but one", {0xAD}, 0, 2, 0x403},
        {"IRQ at the end of a load's last cycle", {0xAD}, 0, 3, 0x404},
        // BNE +2 (taken, three cycles: 0 1 2), then NOP at 0404
        {"IRQ at a taken branch's first cycle", {0xD0, 0x02}, 0, 0, 0x404},
        {"IRQ at a taken branch's second cycle: not noticed until the next instruction ends", {0xD0, 0x02}, 0, 1, 0x405},
        // BNE -16 (taken, into the page before: four cycles), then NOP at 03F2
        {"IRQ at the third cycle of a branch to another page", {0xD0, 0xF0}, 0, 2, 0x3F2},
        {"IRQ at the last cycle of a branch to another page", {0xD0, 0xF0}, 0, 3, 0x3F3},
        // BEQ not taken: two cycles
        {"IRQ at the first cycle of a branch not taken", {0xF0, 0x02}, 0, 0, 0x402},
        {"IRQ at the last cycle of a branch not taken", {0xF0, 0x02}, 0, 1, 0x403},
    };
    for (const auto& t : kCases)
    {
        M6502 c = Start(t.program);
        m6502_set_p(&c, t.p);
        g_bus.irq_from = t.from;
        g_bus.mem[0x1FE] = 0; // what PLP gets
        Expect(t.what, ReturnsTo(c), t.to);
    }

    // The way into a handler: 7 cycles, bit 4 of the flags clear, bit 5 set, I set afterwards
    M6502 c = Start({});
    g_bus.irq_from = 0;
    m6502_set_p(&c, 0xCB);
    m6502_step(&c);
    const uint64_t before = c.cycles;
    m6502_step(&c);
    Expect("the way into a handler, cycles", (uint32_t)(c.cycles - before), 7);
    Expect("the flags on the stack", g_bus.mem[0x1FB], 0xEB);
    Expect("the handler", c.pc, 0x500);
    Expect("the flags in the handler", m6502_p(&c), 0xEF);
    Expect("the stack pointer in the handler", c.s, 0xFA);

    // RTI that allows interrupts: no other instruction runs in between
    c = Start({0x40});
    m6502_set_p(&c, 4);
    g_bus.irq_from = 0;
    g_bus.mem[0x1FE] = 0, g_bus.mem[0x1FF] = 0x34, g_bus.mem[0x100] = 0x12;
    Expect("IRQ waiting at RTI", ReturnsTo(c), 0x1234);

    // An NMI comes once per change, also with the I flag set, and even while it asks for one again
    c = Start({});
    m6502_set_p(&c, 4);
    g_bus.nmi_at = 0;
    Expect("NMI", ReturnsTo(c), 0x401);
    Expect("NMI's handler", c.pc, 0x600);
    Expect("NMI a second time", ReturnsTo(c), 0);

    // An NMI at a branch waits like an IRQ (above). MesenCE's way, for comparisons only, differs in one case
#ifdef M6502_NMI_LIKE_MESENCE
    const uint32_t second = 0x404;
#else
    const uint32_t second = 0x405;
#endif
    const struct
    {
        const char* what;
        uint8_t op, d;
        uint64_t at; // the cycle at whose end it comes
        uint32_t to;
    } kBranches[] = {
        {"NMI at a taken branch's first cycle", 0xD0, 0x02, 0, 0x404},
        {"NMI at a taken branch's second cycle: not noticed until the next instruction ends", 0xD0, 0x02, 1, second},
        {"NMI at a taken branch's last cycle", 0xD0, 0x02, 2, 0x405},
        {"NMI at the second cycle of a branch to another page", 0xD0, 0xF0, 1, 0x3F2},
        {"NMI at the third cycle of a branch to another page", 0xD0, 0xF0, 2, 0x3F2},
        {"NMI at the last cycle of a branch to another page", 0xD0, 0xF0, 3, 0x3F3},
        {"NMI at the first cycle of a branch not taken", 0xF0, 0x02, 0, 0x402},
        {"NMI at the last cycle of a branch not taken", 0xF0, 0x02, 1, 0x403},
    };
    for (const auto& t : kBranches)
    {
        c = Start({t.op, t.d});
        g_bus.nmi_at = t.at;
        Expect(t.what, ReturnsTo(c), t.to);
    }

    // BRK (cycles 0 to 6) with an NMI on the way: up to the fourth cycle it takes BRK over
    for (uint64_t at = 0; at < 7; at++)
    {
        c = Start({0x00, 0xFF});
        g_bus.nmi_at = at;
        m6502_step(&c);
        Expect("BRK with an NMI: the handler", c.pc, at < 4 ? 0x600 : 0x500);
        Expect("BRK with an NMI: the flags on the stack", g_bus.mem[0x1FB], 0x30);
        Expect("BRK's return address", g_bus.mem[0x1FC], 0x02);
        Expect("BRK asks for no interrupt", c.interrupt, 0);
        m6502_step(&c);
        Expect("an NMI that came later follows after one instruction", c.interrupt, at < 4 ? 0 : M6502_NMI);
    }
    // An IRQ's way in, taken over by an NMI
    c = Start({});
    g_bus.irq_from = 0, g_bus.nmi_at = 4;
    m6502_step(&c), m6502_step(&c);
    Expect("IRQ taken over by an NMI", c.pc, 0x600);
    Expect("its flags on the stack", g_bus.mem[0x1FB], 0x20);

    // Reset and power
    c = Start({});
    c.a = 1, c.x = 2, c.y = 3, c.s = 1, c.jammed = 1, c.interrupt = 1, c.lines = M6502_NMI;
    m6502_set_p(&c, 0xC3);
    m6502_reset(&c);
    Expect("reset, pc", c.pc, 0x700);
    Expect("reset, cycles", (uint32_t)c.cycles, 7);
    Expect("reset, s", c.s, 0xFE);
    Expect("reset, flags", m6502_p(&c), 0xE7);
    Expect("reset keeps A, X, Y", (uint32_t)(c.a << 16 | c.x << 8 | c.y), 0x010203);
    Expect("reset frees a jammed chip and forgets interrupts", c.jammed | c.interrupt | c.lines, 0);
    for (uint32_t k = 0; k < g_bus.count; k++)
        Expect("reset writes nothing", (uint8_t)g_bus.log[k].kind, 'r');
    c.a = 9;
    m6502_power(&c);
    Expect("power, pc", c.pc, 0x700);
    Expect("power, a and s", (uint32_t)(c.a << 8 | c.s), 0xFD);
    Expect("power, flags", m6502_p(&c), 0x24);

    // The console stops the processor for three cycles: they count, and an interrupt that is asked for
    // meanwhile is noticed as if the read had started late
    c = Start({0xAD, 0x00, 0x20});
    g_bus.stop_at = 3, g_bus.irq_from = 5;
    m6502_step(&c);
    Expect("a load that has to wait, cycles", (uint32_t)c.cycles, 7);
    Expect("an IRQ in the last cycle of the wait", c.interrupt, M6502_IRQ);
    c = Start({0xAD, 0x00, 0x20});
    g_bus.stop_at = 3, g_bus.irq_from = 6;
    m6502_step(&c);
    Expect("an IRQ in the read behind the wait", c.interrupt, 0);
    // SHX $2010,Y: cycles 0 to 4. A wait before its fourth cycle, the useless read, changes what it stores
    for (uint64_t at = 0; at < 4; at++)
    {
        c = Start({0x9E, 0x10, 0x20});
        c.x = 0xFF, c.y = 1;
        g_bus.stop_at = at;
        m6502_step(&c);
        Expect("SHX with a wait", g_bus.mem[0x2011], at == 3 ? 0xFF : 0x21);
    }

    // No decimal arithmetic, whatever the D flag says
    c = Start({0xF8, 0xA9, 0x09, 0x69, 0x01});
    for (int k = 0; k < 3; k++)
        m6502_step(&c);
    Expect("9 + 1 with the D flag", c.a, 0x0A);
    // A jammed chip only goes on reading
    c = Start({0x02});
    m6502_step(&c);
    g_bus.irq_from = 0, g_bus.nmi_at = c.cycles;
    c.limit = c.cycles + 50;
    m6502_run(&c);
    Expect("a jammed chip stays", c.pc, 0x401);
    Expect("a jammed chip lets time pass", (uint32_t)c.cycles, 61);
}

// ---- 2. recompiled code against the interpreter ----

struct Side
{
    M6502 cpu;
    TestBus bus;
    bool changed; // the program in memory isn't what it was any more
};

static uint32_t Crc32(const uint8_t* p, uint32_t n)
{
    uint32_t crc = ~0u;
    while (n--)
    {
        crc ^= *p++;
        for (int k = 0; k < 8; k++)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1)));
    }
    return ~crc;
}

static uint64_t g_native = 0, g_native_cycles = 0, g_cycles = 0; // entries, and time spent there and in all

static void RunTurn(Side& s, const TestProgram* p)
{
    M6502* c = &s.cpu;
    if (!p)
        return m6502_run(c);
    while (c->cycles < c->limit)
    {
        const M6502Block* b = nullptr;
        if (c->code_changed)
        {
            c->code_changed = 0;
            s.changed = true;
        }
        if (!c->interrupt && !c->jammed)
            for (uint32_t k = 0; k < p->block_count && !b; k++)
                if (p->blocks[k].addr == c->pc && (!s.changed || Crc32(s.bus.mem + p->blocks[k].first, p->blocks[k].size) == p->blocks[k].crc))
                    b = &p->blocks[k];
        const uint64_t before = c->cycles;
        if (b)
            b->run(c), g_native++, g_native_cycles += c->cycles - before;
        else
            m6502_step(c);
        g_cycles += c->cycles - before;
    }
}

static void TestRecompiled()
{
    static Side a, b; // a: interpreter only; b: recompiled code where there is some
    static uint8_t clean[0x10000];
    uint64_t turns = 0, accesses = 0, own_code = 0;
    for (const TestProgram& p : programs)
    {
        g_rng = 0x65;
        for (uint8_t& v : clean)
            v = (uint8_t)Rnd();
        const uint8_t handler[] = {0xE6, 0x10, 0x40}, vectors[] = {0x00, 0x03, 0x00, 0x03, 0x00, 0x03}; // INC $10, RTI
        memcpy(clean + 0x300, handler, sizeof handler);
        memcpy(clean + 0xFFFA, vectors, sizeof vectors);
        memcpy(clean + p.base, p.bytes, p.size);
        for (uint32_t k = 0; k < p.block_count; k++)
            if (Crc32(clean + p.blocks[k].first, p.blocks[k].size) != p.blocks[k].crc)
                Fail("a block's CRC doesn't match its program");
        const uint32_t rounds = p.start_count > 1 ? 12 : 300;
        for (uint32_t s = 0; s < p.start_count; s++)
            for (uint32_t round = 0; round < rounds; round++)
            {
                g_rng = ((uint64_t)p.starts[s] << 20) + round * 977 + 1 + (uint64_t)(&p - programs) * 77777;
                M6502 c = RandomState(nullptr);
                c.pc = p.starts[s];
                if (p.base < 0x200 && round & 1)
                    c.s = (uint8_t)(p.base + Rnd() % 6);
                a.cpu = b.cpu = c;
                a.cpu.user = &a.bus;
                b.cpu.user = &b.bus;
                for (Side* side : {&a, &b})
                {
                    side->changed = false;
                    side->bus.code_first = p.base;
                    side->bus.code_end = p.base + p.size;
                }
                memcpy(a.bus.mem, clean, sizeof clean);
                memcpy(b.bus.mem, clean, sizeof clean);
                bool stop = false;
                int outside = 0; // turns since it left the program: from there on it's the same interpreter twice
                for (int turn = 0; turn < 24 && !stop && outside < 3; turn++) // short turns, with interrupts at any moment
                {
                    const uint32_t len = 1 + Rnd() % (round & 1 ? 300 : 20), what = Rnd() % 8;
                    const uint64_t at = a.cpu.cycles + Rnd() % len;
                    for (Side* side : {&a, &b})
                    {
                        side->bus.count = 0;
                        side->bus.irq_from = what == 0 ? at : kNever;
                        side->bus.irq_to = at + 12;
                        side->bus.nmi_at = what == 1 ? at : kNever;
                        side->bus.stop_at = what >= 6 ? at : kNever;
                        side->cpu.limit = side->cpu.cycles + len;
                        RunTurn(*side, side == &b ? &p : nullptr);
                    }
                    turns++;
                    outside = a.cpu.pc - p.base < p.size ? 0 : outside + 1;
                    accesses += a.bus.count;
                    bool same = a.bus.count == b.bus.count;
                    for (uint32_t i = 0; same && i < a.bus.count; i++)
                    {
                        const BusAccess &x = a.bus.log[i], &y = b.bus.log[i];
                        same = x.at == y.at && x.addr == y.addr && x.data == y.data && x.kind == y.kind;
                    }
                    const std::string diff = Differences(a.cpu, b.cpu);
                    if (!same || !diff.empty())
                    {
                        char t[96];
                        snprintf(t, sizeof t, "program %d start %04X round %u turn %d:", (int)(&p - programs), p.starts[s], round, turn);
                        Fail(t + diff + (same ? "" : " bus accesses"));
                        stop = true;
                    }
                }
                if (!stop && memcmp(a.bus.mem, b.bus.mem, sizeof clean) != 0)
                    Fail("memory differs");
                own_code += b.changed;
            }
    }
    printf("recompiled against interpreted: %llu turns, %llu bus accesses, %llu entries into recompiled code, %llu %% of the "
           "time there, %llu runs changed their own program\n",
           (unsigned long long)turns, (unsigned long long)accesses, (unsigned long long)g_native,
           (unsigned long long)(g_native_cycles * 100 / g_cycles), (unsigned long long)own_code);
    if (g_native_cycles * 4 < g_cycles || own_code < 100)
        Fail("recompiled code hardly ran, or hardly changed itself");
}

// ---- 3. the published tests ----

static M6502 ReadState(const Json& s)
{
    M6502 c = {};
    c.a = (uint8_t)s.N("a"), c.x = (uint8_t)s.N("x"), c.y = (uint8_t)s.N("y"), c.s = (uint8_t)s.N("s"), c.pc = (uint16_t)s.N("pc");
    m6502_set_p(&c, s.N("p"));
    return c;
}

static void TestFile(const char* path)
{
    static TestBus bus;
    Json all;
    if (!ReadTestFile(path, all))
        return Fail(std::string(path) + ": can't be opened, not a test file, or cut off");
    uint32_t bad = 0;
    bus.irq_from = bus.irq_to = bus.nmi_at = bus.stop_at = kNever;
    for (const Json& t : all.items)
    {
        const Json &from = t["initial"], &to = t["final"], &cycles = t["cycles"];
        M6502 c = ReadState(from), want = ReadState(to);
        c.user = &bus;
        want.cycles = cycles.items.size();
        for (const Json& m : from["ram"].items)
            bus.mem[(uint16_t)m.items[0].number] = (uint8_t)m.items[1].number;
        bus.count = 0;
        m6502_step(&c);
        want.jammed = c.jammed;
        std::string diff = Differences(c, want);
        for (const Json& m : to["ram"].items)
            if (bus.mem[(uint16_t)m.items[0].number] != (uint8_t)m.items[1].number)
                diff += " memory";
        bool same = cycles.items.size() == bus.count;
        for (size_t i = 0; same && i < bus.count; i++)
        {
            const Json& w = cycles.items[i];
            const BusAccess& g = bus.log[i];
            same = g.at == i && w.items[0].number == g.addr && w.items[1].number == g.data && w.items[2].text[0] == g.kind;
        }
        if (!same)
            diff += " bus accesses";
        if (!diff.empty() && ++bad == 1)
            Fail(std::string(path) + ": " + t["name"].text + diff);
        for (const Json* s : {&from, &to})
            for (const Json& m : (*s)["ram"].items)
                bus.mem[(uint16_t)m.items[0].number] = 0;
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
        TestInterrupts();
        TestRecompiled();
#ifndef M6502_NMI_LIKE_MESENCE // expected.inc holds the hardware's way
        TestExpected(false);
#endif
    }
    printf(g_failed ? "%d FAILED\n" : "all 6502 tests passed\n", g_failed);
    return g_failed ? 1 : 0;
}
