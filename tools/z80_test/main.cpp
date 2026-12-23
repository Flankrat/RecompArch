// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_z80_test: checks the Z80 (tools/z80, tools/cpu8, runtime/z80).
//
//   recomparch_z80_test                 0. every instruction against the results in expected.inc
//                                       1. decimal arithmetic against plain numbers, and interrupts
//                                       2. recompiled code against the interpreter: same registers,
//                                          same memory, the same bus accesses at the same moments
//   recomparch_z80_test <file.json>...  3. the interpreter against published one-instruction tests:
//                                          github.com/SingleStepTests/z80 (MIT), folder v1. They
//                                          aren't part of the repository.
//   recomparch_z80_test --expected      writes a new expected.inc (its head says when that is right)
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#define Z80_IMPLEMENT
#include "test_bus.h"
#include "z80/z80_blocks.h"
#include "z80_interp.inc" // made by tools/z80/gen_interp.py

struct TestProgram
{
    const uint8_t* bytes;
    uint32_t size;
    const uint16_t* starts;
    uint32_t start_count;
    const Z80Block* blocks;
    uint32_t block_count;
};
#include "z80_programs.inc" // made by tools/z80_test/make_tests.py
#include "expected.inc"     // kept in the repository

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

static std::string Differences(const Z80& x, const Z80& y)
{
    std::string s;
    auto check = [&s](const char* name, uint32_t a, uint32_t b) {
        char t[64];
        snprintf(t, sizeof t, " %s %X/%X", name, a, b);
        if (a != b)
            s += t;
    };
#define SAME(r) check(#r, x.r, y.r)
    SAME(a), SAME(f), SAME(b), SAME(c), SAME(d), SAME(e), SAME(h), SAME(l), SAME(ixh), SAME(ixl), SAME(iyh), SAME(iyl);
    SAME(sp), SAME(pc), SAME(wz), SAME(af2), SAME(bc2), SAME(de2), SAME(hl2), SAME(i), SAME(r), SAME(iff1), SAME(iff2);
    SAME(im), SAME(q), SAME(after_ei), SAME(after_ld_a_ir), SAME(halted);
#undef SAME
    if (x.cycles != y.cycles)
        check("cycles", (uint32_t)x.cycles, (uint32_t)y.cycles);
    return s;
}

static Z80 RandomState()
{
    Z80 c = {};
    for (uint8_t* r : {&c.a, &c.f, &c.b, &c.c, &c.d, &c.e, &c.h, &c.l, &c.ixh, &c.ixl, &c.iyh, &c.iyl, &c.i, &c.r})
        *r = (uint8_t)Rnd();
    for (uint16_t* r : {&c.sp, &c.wz, &c.af2, &c.bc2, &c.de2, &c.hl2})
        *r = (uint16_t)Rnd();
    c.iff1 = c.iff2 = Rnd() & 1;
    c.im = (uint8_t)(Rnd() % 3);
    c.q = Rnd() & 1 ? c.f : 0;
    return c;
}

// ---- 0. every instruction against known results ----
// Recompiled code and interpreter come from one description, so they agree about a wrong one too.
// Here every instruction runs from random states, also with an interrupt waiting; everything it
// leaves behind goes into one number per prefix and 8 opcodes.

static uint32_t ResultsOf(uint32_t prefix, uint32_t group)
{
    static TestBus bus;
    static const uint8_t kPrefix[7] = {0, 0xCB, 0xED, 0xDD, 0xFD, 0xDD, 0xFD};
    uint32_t sum = 2166136261u;
    auto add = [&sum](uint64_t v) {
        for (int i = 0; i < 8; i++, v >>= 8)
            sum = (sum ^ (uint8_t)v) * 16777619u;
    };
    for (uint32_t op = group * 8; op < group * 8 + 8; op++)
        for (uint32_t round = 0; round < 64; round++)
        {
            g_rng = ((uint64_t)prefix << 16 | op << 8 | round) * 0x9E3779B97F4A7C15ull | 1;
            Rnd();
            Z80 c = RandomState();
            c.user = &bus;
            c.pc = (uint16_t)Rnd();
            if (round & 1) // block instructions near their end, and small numbers
                c.b = Rnd() & 3, c.c = Rnd() & 3;
            c.after_ei = Rnd() % 4 == 0, c.after_ld_a_ir = Rnd() % 4 == 0;
            for (uint32_t a = 0; a < 0x10000; a += 8)
            {
                const uint64_t v = (a + 1) * 0x9E3779B97F4A7C15ull;
                memcpy(bus.mem + a, &v, 8);
            }
            uint32_t at = c.pc;
            auto put = [&at](uint32_t v) { bus.mem[at++ & 0xFFFF] = (uint8_t)v; };
            if (prefix)
                put(kPrefix[prefix]);
            if (prefix > 4)
                put(0xCB), put(Rnd());
            put(op);
            bus.count = 0;
            z80_step(&c);
            c.int_line = round > 48, c.nmi_pending = round == 63;
            if (c.int_line)
                z80_step(&c);
            for (uint32_t v : {c.a, c.f, c.b, c.c, c.d, c.e, c.h, c.l, c.ixh, c.ixl, c.iyh, c.iyl, c.i, c.r, c.iff1, c.iff2, c.im, c.q,
                               c.after_ei, c.after_ld_a_ir, c.halted, c.nmi_pending})
                add(v);
            for (uint32_t v : {c.sp, c.pc, c.wz, c.af2, c.bc2, c.de2, c.hl2})
                add(v);
            add(c.cycles);
            for (uint32_t i = 0; i < bus.count; i++)
                add(bus.log[i].at << 32 | (uint32_t)bus.log[i].addr << 16 | bus.log[i].data << 8 | (uint8_t)bus.log[i].kind);
        }
    return sum;
}

static void TestExpected(bool print)
{
    for (uint32_t k = 0; k < 7 * 32; k++)
    {
        const uint32_t sum = ResultsOf(k / 32, k % 32);
        if (print)
            printf("0x%08X,%s", sum, k % 8 == 7 ? "\n" : " ");
        else if (sum != kExpected[k])
        {
            static const char* const kNames[7] = {"", "CB ", "ED ", "DD ", "FD ", "DD CB ", "FD CB "};
            char t[96];
            snprintf(t, sizeof t, "%s%02X to %02X do something else than before (expected.inc)", kNames[k / 32], k % 32 * 8, k % 32 * 8 + 7);
            Fail(t);
        }
    }
}

// ---- 1. arithmetic and interrupts ----

static void TestArithmetic()
{
    Z80 c = {};
    for (uint32_t a = 0; a < 100; a++) // two-digit decimal numbers through ADD / SUB and DAA
        for (uint32_t b = 0; b < 100; b++)
        {
            uint32_t ba = a / 10 << 4 | a % 10, bb = b / 10 << 4 | b % 10;
            c.a = (uint8_t)z80_add8(&c, ba, bb, 0);
            z80_daa(&c);
            if (c.a != ((a + b) / 10 % 10 << 4 | (a + b) % 10) || (c.f & 1) != (a + b > 99))
                Fail("DAA after ADD");
            c.a = (uint8_t)z80_sub8(&c, ba, bb, 0);
            z80_daa(&c);
            uint32_t w = (a + 100 - b) % 100;
            if (c.a != (w / 10 << 4 | w % 10) || (c.f & 1) != (a < b))
                Fail("DAA after SUB");
        }
}

static void TestInterrupts()
{
    static TestBus bus;
    // EI, NOP, NOP: an interrupt comes only behind the first NOP; then the three modes and the NMI
    const uint8_t program[] = {0xFB, 0x00, 0x00, 0x76};
    memcpy(bus.mem, program, sizeof program);
    bus.mem[0x12FF] = 0x34, bus.mem[0x1300] = 0x56; // the table of mode 2 (I = 12h, bus byte FFh)
    for (uint8_t im = 0; im < 3; im++)
    {
        Z80 c = {};
        c.user = &bus;
        c.sp = 0x8000, c.i = 0x12, c.im = im, c.int_line = 1;
        bus.count = 0;
        z80_step(&c);
        z80_step(&c);
        if (c.pc != 2)
            Fail("an interrupt right behind EI");
        uint64_t before = c.cycles;
        z80_step(&c);
        const uint32_t want = im == 2 ? 0x5634 : 0x38;
        if (c.pc != want || c.iff1 || c.sp != 0x7FFE || bus.mem[0x7FFE] != 2 || c.cycles - before != (im == 2 ? 19u : 13u))
            Fail("interrupt mode " + std::to_string(im));
    }
    Z80 c = {};
    c.user = &bus;
    c.sp = 0x8000, c.pc = 3, c.iff1 = c.iff2 = 1;
    z80_step(&c);
    c.limit = 400;
    z80_run(&c); // it sleeps, 4 cycles at a time
    if (!c.halted || c.pc != 4 || c.cycles != 400)
        Fail("HALT");
    c.nmi_pending = 1;
    z80_step(&c);
    if (c.pc != 0x66 || c.halted || c.iff1 || !c.iff2 || c.cycles != 411 || bus.mem[0x7FFE] != 4)
        Fail("NMI out of HALT");
}

// ---- 2. recompiled code against the interpreter ----

struct Side
{
    Z80 cpu;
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

static uint64_t g_native = 0, g_steps = 0;

static void RunTurn(Side& s, const TestProgram* p)
{
    Z80* c = &s.cpu;
    if (!p)
        return z80_run(c);
    while (c->cycles < c->limit)
    {
        const Z80Block* b = nullptr;
        if (c->code_changed)
        {
            c->code_changed = 0;
            s.changed = true;
        }
        if (!z80_irq_ready(c) && !c->halted)
            for (uint32_t k = 0; k < p->block_count && !b; k++)
                if (p->blocks[k].addr == c->pc)
                    b = &p->blocks[k];
        if (b && s.changed && Crc32(s.bus.mem + b->first, b->size) != b->crc)
            b = nullptr;
        if (b)
            b->run(c), g_native++;
        else
            z80_step(c), g_steps++;
    }
}

static void TestRecompiled()
{
    static Side a, b; // a: interpreter only; b: recompiled code where there is some
    static uint8_t clean[0x10000];
    uint64_t turns = 0, accesses = 0, own_code = 0;
    for (const TestProgram& p : programs)
    {
        g_rng = 0x80;
        for (uint8_t& v : clean)
            v = (uint8_t)Rnd();
        memcpy(clean + program_base, p.bytes, p.size);
        clean[0x38] = clean[0x66] = 0x18, clean[0x39] = clean[0x67] = 0xFE; // interrupts end in a loop
        for (uint32_t k = 0; k < p.block_count; k++)
            if (Crc32(clean + p.blocks[k].first, p.blocks[k].size) != p.blocks[k].crc)
                Fail("a block's CRC doesn't match its program");
        for (uint32_t s = 0; s < p.start_count; s++)
            for (uint32_t round = 0; round < 12; round++)
            {
                g_rng = ((uint64_t)p.starts[s] << 20) + round * 977 + 1 + (uint64_t)(&p - programs) * 77777;
                Z80 c = RandomState();
                c.pc = p.starts[s];
                a.cpu = b.cpu = c;
                a.cpu.user = &a.bus;
                b.cpu.user = &b.bus;
                if (round % 4 == 3) // now and then it writes over itself
                    a.cpu.h = b.cpu.h = a.cpu.d = b.cpu.d = a.cpu.ixh = b.cpu.ixh = a.cpu.iyh = b.cpu.iyh = (uint8_t)(program_base >> 8);
                for (Side* side : {&a, &b})
                {
                    side->changed = false;
                    side->bus.code_first = program_base;
                    side->bus.code_end = program_base + p.size;
                }
                memcpy(a.bus.mem, clean, sizeof clean);
                memcpy(b.bus.mem, clean, sizeof clean);
                bool stop = false;
                for (int turn = 0; turn < 24 && !stop; turn++) // short turns, sometimes with an interrupt behind one
                {
                    uint32_t len = 1 + Rnd() % (round & 1 ? 300 : 20), what = Rnd() % 24;
                    for (Side* side : {&a, &b})
                    {
                        side->bus.count = 0;
                        side->cpu.limit = side->cpu.cycles + len;
                        side->cpu.int_line = what == 0;
                        side->cpu.nmi_pending = what == 1;
                        RunTurn(*side, side == &b ? &p : nullptr);
                    }
                    turns++;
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
    printf("recompiled against interpreted: %llu turns, %llu bus accesses, %llu entries into recompiled code, %llu single "
           "steps beside it, %llu runs changed their own program\n",
           (unsigned long long)turns, (unsigned long long)accesses, (unsigned long long)g_native, (unsigned long long)g_steps,
           (unsigned long long)own_code);
    if (g_native < 1000)
        Fail("recompiled code hardly ran");
}

// ---- 3. the published tests ----

// Just enough JSON: numbers, strings, null, lists, objects.
struct Json
{
    double number = 0;
    bool null = false;
    std::string text;
    std::vector<Json> items;
    std::vector<std::string> keys; // an object's, in the order of items
    const Json& operator[](const char* key) const
    {
        static const Json none;
        for (size_t i = 0; i < keys.size(); i++)
            if (keys[i] == key)
                return items[i];
        return none;
    }
    uint32_t N(const char* key) const { return (uint32_t)(*this)[key].number; }
};

struct JsonReader
{
    const char *p, *end;
    bool ok = true;
    void Space()
    {
        while (p < end && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t' || *p == ','))
            p++;
    }
    std::string Text()
    {
        std::string s;
        for (p++; p < end && *p != '"'; p++)
            s += *p;
        if (p < end)
            p++;
        else
            ok = false;
        return s;
    }
    Json Read(int depth = 0)
    {
        Json j;
        Space();
        if (p >= end || depth > 8)
            return ok = false, j;
        if (*p == '"')
            j.text = Text();
        else if (*p == '[' || *p == '{')
        {
            const char close = *p++ == '[' ? ']' : '}';
            for (Space(); ok && p < end && *p != close; Space())
            {
                if (close == '}')
                {
                    if (*p != '"')
                        return ok = false, j;
                    j.keys.push_back(Text());
                    Space();
                    if (p >= end || *p++ != ':')
                        return ok = false, j;
                }
                j.items.push_back(Read(depth + 1));
            }
            if (p >= end)
                ok = false;
            else
                p++;
        }
        else if (*p == 'n')
            j.null = true, p += 4;
        else if (*p == '-' || (*p >= '0' && *p <= '9'))
        {
            char* q;
            j.number = strtod(p, &q);
            p = q;
        }
        else
            ok = false;
        return j;
    }
};

static Z80 ReadState(const Json& s)
{
    Z80 c = {};
    c.a = (uint8_t)s.N("a"), c.f = (uint8_t)s.N("f"), c.b = (uint8_t)s.N("b"), c.c = (uint8_t)s.N("c");
    c.d = (uint8_t)s.N("d"), c.e = (uint8_t)s.N("e"), c.h = (uint8_t)s.N("h"), c.l = (uint8_t)s.N("l");
    c.ixh = (uint8_t)(s.N("ix") >> 8), c.ixl = (uint8_t)s.N("ix"), c.iyh = (uint8_t)(s.N("iy") >> 8), c.iyl = (uint8_t)s.N("iy");
    c.sp = (uint16_t)s.N("sp"), c.pc = (uint16_t)s.N("pc"), c.wz = (uint16_t)s.N("wz");
    c.af2 = (uint16_t)s.N("af_"), c.bc2 = (uint16_t)s.N("bc_"), c.de2 = (uint16_t)s.N("de_"), c.hl2 = (uint16_t)s.N("hl_");
    c.i = (uint8_t)s.N("i"), c.r = (uint8_t)s.N("r"), c.im = (uint8_t)s.N("im");
    c.iff1 = (uint8_t)s.N("iff1"), c.iff2 = (uint8_t)s.N("iff2"), c.q = (uint8_t)s.N("q");
    c.after_ei = (uint8_t)s.N("ei"), c.after_ld_a_ir = (uint8_t)s.N("p");
    return c;
}

// The tests list the pins of every cycle; an access is where the chip says "read" or "write".
static std::vector<BusAccess> ReadAccesses(const Json& cycles)
{
    std::vector<BusAccess> list;
    for (size_t t = 0; t < cycles.items.size(); t++)
    {
        const Json& now = cycles.items[t];
        if (now.items.size() != 3 || now.items[2].text.size() != 4)
            continue;
        const std::string& pins = now.items[2].text; // "rwmi"
        if (pins[0] != 'r' && pins[1] != 'w')
            continue;
        BusAccess e = {};
        const bool port = pins[3] == 'i', write = pins[1] == 'w';
        e.at = t - (port ? 2 : 1); // the address was there earlier
        e.addr = (uint16_t)now.items[0].number;
        e.kind = port ? (write ? 'o' : 'i') : (write ? 'w' : 'r');
        const Json& data = write || t + 1 >= cycles.items.size() ? now.items[1] : cycles.items[t + 1].items[1];
        e.data = (uint8_t)data.number;
        list.push_back(e);
    }
    return list;
}

static void TestFile(const char* path)
{
    static TestBus bus;
    FILE* f = fopen(path, "rb");
    if (!f)
        return Fail(std::string("can't open ") + path);
    std::string data;
    static char buf[65536];
    for (size_t n; (n = fread(buf, 1, sizeof buf, f)) > 0;)
        data.append(buf, n);
    fclose(f);
    JsonReader in{data.data(), data.data() + data.size()};
    const Json all = in.Read();
    if (!in.ok || all.items.empty())
        return Fail(std::string(path) + ": not a test file, or cut off");
    uint32_t bad = 0;
    for (const Json& t : all.items)
    {
        const Json &from = t["initial"], &to = t["final"], &cycles = t["cycles"], &ports = t["ports"];
        Z80 c = ReadState(from), want = ReadState(to);
        c.user = want.user = &bus;
        want.cycles = cycles.items.size();
        for (const Json& m : from["ram"].items)
            bus.mem[(uint16_t)m.items[0].number] = (uint8_t)m.items[1].number;
        std::vector<uint8_t> given = {0};
        for (const Json& q : ports.items)
            if (q.items[2].text == "r")
                given.insert(given.end() - 1, (uint8_t)q.items[1].number);
        bus.port_data = given.data();
        bus.count = 0;
        do // a DD or FD that means nothing is an instruction of its own here
        {
            c.after_ei = c.after_ld_a_ir = 0;
            z80_execute(&c);
        } while (c.cycles < want.cycles);
        want.halted = c.halted;
        std::string diff = Differences(c, want);
        for (const Json& m : to["ram"].items)
            if (bus.mem[(uint16_t)m.items[0].number] != (uint8_t)m.items[1].number)
                diff += " memory";
        const std::vector<BusAccess> list = ReadAccesses(cycles);
        bool same = list.size() == bus.count;
        for (size_t i = 0; same && i < list.size(); i++)
        {
            const BusAccess &w = list[i], &g = bus.log[i];
            same = w.at == g.at && w.addr == g.addr && w.data == g.data && (w.kind == g.kind || (w.kind == 'r' && g.kind == 'f'));
        }
        if (!same)
            diff += " bus accesses";
        if (!diff.empty() && ++bad == 1)
            Fail(std::string(path) + ": " + t["name"].text + diff);
        for (const Json* s : {&from, &to})
            for (const Json& m : (*s)["ram"].items)
                bus.mem[(uint16_t)m.items[0].number] = 0;
    }
    bus.port_data = nullptr;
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
        TestInterrupts();
        TestRecompiled();
    }
    printf(g_failed ? "%d FAILED\n" : "all Z80 tests passed\n", g_failed);
    return g_failed ? 1 : 0;
}
