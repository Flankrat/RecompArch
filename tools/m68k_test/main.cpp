// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_m68k_test: checks the 68000 (tools/m68k, runtime/m68k).
//
//   recomparch_m68k_test                 0. every opcode against the results in expected.inc
//                                        1. arithmetic against plain, slow versions of it
//                                        2. recompiled code against the interpreter: same registers,
//                                           same memory, the same bus accesses at the same moments
//   recomparch_m68k_test <file.json.bin>...
//                                        3. the interpreter against published one-instruction tests:
//                                           github.com/SingleStepTests/m68000 (MIT), folder v1. They
//                                           aren't part of the repository.
//   recomparch_m68k_test --expected      writes a new expected.inc (its head says when that is right)
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <string>
#include <vector>

#define M68K_IMPLEMENT
#include "test_bus.h"
#include "m68k/m68k_blocks.h"
#include "m68k_interp.inc" // made by tools/m68k/gen_interp.py

struct TestProgram
{
    uint32_t base;
    const uint16_t* words;
    uint32_t word_count;
    const uint32_t* starts;
    uint32_t start_count;
    const M68kBlock* blocks;
    uint32_t block_count;
};
#include "m68k_programs.inc" // made by tools/m68k_test/make_tests.py
#include "expected.inc"      // kept in the repository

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

// ---- 0. every opcode against known results ----
// Recompiled code and interpreter come from one description, so they agree about a wrong one too.
// Here each of the 65,536 opcode words runs from random states, in both modes, also while tracing and
// with an interrupt waiting; everything it leaves behind goes into one number per 64 opcodes.

static uint8_t Background(uint32_t a)
{
    a *= 0x9E3779B1u;
    return (uint8_t)(a >> 24 ^ a >> 13);
}

static uint32_t ResultsOf(TestBus& bus, uint32_t group)
{
    uint32_t sum = 2166136261u;
    auto add = [&sum](uint64_t v) {
        for (int i = 0; i < 8; i++, v >>= 8)
            sum = (sum ^ (uint8_t)v) * 16777619u;
    };
    for (uint32_t op = group * 64; op < group * 64 + 64; op++)
        for (uint32_t round = 0; round < 16; round++)
        {
            g_rng = ((uint64_t)op << 8 | round) * 0x9E3779B97F4A7C15ull | 1;
            Rnd();
            M68k c = {};
            c.user = &bus;
            for (int i = 0; i < 8; i++)
            {
                c.d[i] = Rnd() << 16 ^ Rnd();
                c.a[i] = Rnd() << 16 ^ Rnd();
                if (round & 3) // mostly even addresses, or word accesses would only show address errors
                    c.d[i] &= ~1u, c.a[i] &= ~1u;
                if (round == 5)
                    c.d[i] = Rnd() % 3 ? 0xFFFFFFFF * (Rnd() & 1) : 0x80000000 >> Rnd() % 32; // limits
            }
            c.other_sp = (Rnd() << 8 ^ Rnd()) & ~1u;
            c.a[7] &= ~1u;
            m68k_set_sr(&c, Rnd());
            c.t = round == 7;
            c.pc = (Rnd() << 8 ^ Rnd()) & 0xFFFFFE;
            c.ird = (uint16_t)op;
            c.irc = (uint16_t)(Rnd() & (round & 3 ? 0xFFFE : 0xFFFF));
            c.irq = round > 12 ? (uint8_t)(1 + Rnd() % 7) : 0;
            c.irq_nmi = Rnd() & 1;
            bus.count = 0;
            m68k_step(&c);
            for (int i = 0; i < 8; i++)
                add((uint64_t)c.d[i] << 32 | c.a[i]);
            add(c.other_sp), add(c.cycles), add(m68k_get_sr(&c)), add(c.stopped | c.halted << 1 | c.irq_nmi << 2);
            if (!c.halted)
                add((uint64_t)c.pc << 32 | (uint32_t)c.ird << 16 | c.irc);
            for (uint32_t i = 0; i < bus.count; i++)
            {
                const BusAccess& e = bus.log[i];
                add(e.at << 32 | e.addr), add((uint64_t)e.data << 16 | (uint32_t)e.fc << 8 | (uint32_t)e.write << 4 | e.bytes);
                for (uint32_t k = 0; e.write && k < e.bytes; k++)
                    bus.mem[(e.addr + k) & 0xFFFFFF] = Background((e.addr + k) & 0xFFFFFF);
            }
        }
    return sum;
}

static void TestExpected(bool print)
{
    static TestBus bus;
    bus.mem = (uint8_t*)malloc(1u << 24);
    if (!bus.mem)
        return Fail("no memory for the test");
    for (uint32_t a = 0; a < 1u << 24; a++)
        bus.mem[a] = Background(a);
    bus.keep_log = 1;
    for (uint32_t group = 0; group < 1024; group++)
    {
        const uint32_t sum = ResultsOf(bus, group);
        if (print)
            printf("0x%08X,%s", sum, group % 8 == 7 ? "\n" : " ");
        else if (sum != kExpected[group])
        {
            char t[96];
            snprintf(t, sizeof t, "opcodes %04X to %04X do something else than before (expected.inc)", group * 64, group * 64 + 63);
            Fail(t);
        }
    }
    free(bus.mem);
}

// ---- 1. arithmetic ----

static void TestArithmetic()
{
    M68k c = {};
    // Decimal: every pair of two-digit numbers, with and without a carry coming in.
    for (uint32_t a = 0; a < 100; a++)
        for (uint32_t b = 0; b < 100; b++)
            for (uint8_t x = 0; x < 2; x++)
            {
                uint32_t ba = a / 10 << 4 | a % 10, bb = b / 10 << 4 | b % 10, sum = a + b + x;
                c.x = x;
                uint32_t r = m68k_abcd(&c, ba, bb);
                if (r != ((sum / 10 % 10) << 4 | sum % 10) || c.c != (sum > 99))
                    Fail("ABCD " + std::to_string(a) + "+" + std::to_string(b));
                int diff = (int)b - (int)a - x;
                c.x = x;
                r = m68k_sbcd(&c, ba, bb);
                uint32_t want = (uint32_t)(diff + 100) % 100;
                if (r != (want / 10 << 4 | want % 10) || c.c != (diff < 0))
                    Fail("SBCD " + std::to_string(b) + "-" + std::to_string(a));
            }
    // Shifts and rotates against doing them one place at a time.
    for (int bits : {8, 16, 32})
        for (uint32_t n = 0; n < 64; n++)
            for (int k = 0; k < 200; k++)
            {
                uint32_t mask = 0xFFFFFFFFu >> (32 - bits), top = 1u << (bits - 1), v = Rnd() & mask;
                uint8_t x0 = Rnd() & 1;
                for (int op = 0; op < 8; op++)
                {
                    uint32_t w = v;
                    uint8_t x = x0, cy = op == 6 || op == 7 ? x0 : 0, ov = 0;
                    for (uint32_t i = 0; i < n; i++)
                    {
                        bool left = !(op & 1);
                        uint8_t out = left ? (w & top) != 0 : w & 1;
                        uint32_t before = w;
                        w = left ? (w << 1) & mask : w >> 1;
                        if (op == 1) // ASR
                            w |= before & top;
                        if (op == 4 || op == 5) // ROL ROR
                            w |= out ? (left ? 1 : top) : 0;
                        if (op == 6 || op == 7) // ROXL ROXR
                            w |= x ? (left ? 1 : top) : 0;
                        if (op == 0 && ((w ^ before) & top))
                            ov = 1;
                        cy = out;
                        if (op != 4 && op != 5)
                            x = out;
                    }
                    c.x = x0;
                    uint32_t r = op == 0   ? m68k_asl(&c, v, n, bits)
                                 : op == 1 ? m68k_asr(&c, v, n, bits)
                                 : op == 2 ? m68k_lsl(&c, v, n, bits)
                                 : op == 3 ? m68k_lsr(&c, v, n, bits)
                                 : op == 4 ? m68k_rol(&c, v, n, bits)
                                 : op == 5 ? m68k_ror(&c, v, n, bits)
                                 : op == 6 ? m68k_roxl(&c, v, n, bits)
                                           : m68k_roxr(&c, v, n, bits);
                    if (r != w || c.c != cy || c.x != x || c.v != ov || c.n != ((w & top) != 0) || c.z != (w == 0))
                        Fail("shift kind " + std::to_string(op) + " bits " + std::to_string(bits) + " by " + std::to_string(n));
                }
            }
    // Divisions around the largest quotients that fit.
    for (int64_t s : {1, 2, 3, 7, 255, 32767, -1, -2, -7, -32768})
        for (int64_t q : {0, 1, 32766, 32767, 32768, 32769, 65535, 65536, -1, -32767, -32768, -32769})
            for (int64_t rest : {0, 1})
            {
                const int64_t v = q * s + (q * s < 0 ? -rest : rest);
                uint32_t d = (uint32_t)v;
                if (rest >= (s < 0 ? -s : s) || v != (int32_t)v)
                    continue;
                const bool fits = v / s >= -32768 && v / s <= 32767;
                m68k_divs(&c, &d, (uint32_t)s & 0xFFFF);
                if (c.v == fits || d != (fits ? (uint32_t)(v % s) << 16 | ((uint32_t)(v / s) & 0xFFFF) : (uint32_t)v))
                    Fail("DIVS " + std::to_string(v) + " / " + std::to_string(s));
                if (s < 0 || v < 0)
                    continue;
                d = (uint32_t)v;
                m68k_divu(&c, &d, (uint32_t)s);
                if (c.v != (v / s > 65535) || d != (v / s > 65535 ? (uint32_t)v : (uint32_t)(v % s) << 16 | (uint32_t)(v / s)))
                    Fail("DIVU " + std::to_string(v) + " / " + std::to_string(s));
            }
    // Adding and subtracting against wider numbers.
    for (int bits : {8, 16, 32})
        for (int k = 0; k < 20000; k++)
        {
            uint64_t mask = (1ull << bits) - 1, a = Rnd() & mask, b = Rnd() & mask;
            int64_t sa = (int64_t)(a << (64 - bits)) >> (64 - bits), sb = (int64_t)(b << (64 - bits)) >> (64 - bits);
            int64_t lim = 1ll << (bits - 1);
            uint32_t r = m68k_add_z(&c, (uint32_t)a, (uint32_t)b, bits);
            if (r != ((a + b) & mask) || c.c != ((a + b) >> bits) || c.v != (sa + sb >= lim || sa + sb < -lim) || c.z != (r == 0))
                Fail("ADD");
            r = m68k_sub(&c, (uint32_t)a, (uint32_t)b, bits);
            if (r != ((b - a) & mask) || c.c != (a > b) || c.v != (sb - sa >= lim || sb - sa < -lim) || c.z != (r == 0))
                Fail("SUB");
        }
}

// ---- 2. recompiled code against the interpreter ----

struct Side
{
    M68k cpu = {};
    TestBus bus = {};
    bool changed = false; // the program in memory isn't what it was any more
};

const uint32_t kEndLoop = 0x1000; // where every exception goes: a jump to itself

static void PutPrograms(uint8_t* mem)
{
    for (const TestProgram& p : programs)
        for (uint32_t k = 0; k < p.word_count; k++)
        {
            mem[p.base + 2 * k] = (uint8_t)(p.words[k] >> 8);
            mem[p.base + 2 * k + 1] = (uint8_t)p.words[k];
        }
}

static void FillMemory(uint8_t* mem)
{
    g_rng = 0x68000;
    for (uint32_t i = 0; i < 1u << 24; i += 4)
    {
        uint32_t v = Rnd();
        memcpy(mem + i, &v, 4);
    }
    // every exception goes to a jump to itself, at 0x1000
    for (uint32_t i = 0; i < 0x400; i += 4)
    {
        const uint8_t to[4] = {0, 0, 0x10, 0};
        memcpy(mem + i, to, 4);
    }
    mem[0x1000] = 0x60;
    mem[0x1001] = 0xFE;
    PutPrograms(mem);
}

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

// What a console's main loop does: recompiled code where there is some and it still matches
// memory, else one step of the interpreter.
static void RunChunk(Side& s, const TestProgram* p)
{
    M68k* c = &s.cpu;
    if (!p)
        return m68k_run(c);
    while (c->cycles < c->limit)
    {
        const M68kBlock* b = nullptr;
        if (c->code_changed)
        {
            c->code_changed = 0;
            s.changed = true;
        }
        if (!m68k_irq_ready(c) && !c->t && !c->stopped && !c->halted)
            for (uint32_t k = 0; k < p->block_count && !b; k++)
                if (p->blocks[k].addr == c->pc)
                    b = &p->blocks[k];
        // read-ahead words that memory no longer holds are the interpreter's, too
        if (b && s.changed &&
            (Crc32(s.bus.mem + b->first, b->size) != b->crc || c->ird != M68K_IFETCH_WORD(c, c->pc) ||
             c->irc != M68K_IFETCH_WORD(c, c->pc + 2)))
            b = nullptr;
        if (b)
        {
            b->run(c);
            g_native++;
        }
        else
        {
            m68k_step(c);
            g_steps++;
        }
    }
}

static void TestRecompiled()
{
    Side a, b; // a: interpreter only; b: recompiled code where there is some
    a.bus.mem = (uint8_t*)malloc(1u << 24);
    b.bus.mem = (uint8_t*)malloc(1u << 24);
    if (!a.bus.mem || !b.bus.mem)
        return Fail("no memory for the test");
    FillMemory(a.bus.mem);
    memcpy(b.bus.mem, a.bus.mem, 1u << 24);
    a.bus.keep_log = b.bus.keep_log = 1;
    uint64_t runs = 0, accesses = 0, own_code = 0;
    for (const TestProgram& p : programs)
    {
        PutPrograms(a.bus.mem); // an earlier one may have written over this one
        PutPrograms(b.bus.mem);
        for (uint32_t k = 0; k < p.block_count; k++)
            if (Crc32(a.bus.mem + p.blocks[k].first, p.blocks[k].size) != p.blocks[k].crc &&
                p.blocks[k].first + p.blocks[k].size <= p.base + 2 * p.word_count)
                Fail("a block's CRC doesn't match its program");
        for (uint32_t s = 0; s < p.start_count; s++)
            for (int round = 0; round < 12; round++)
            {
                g_rng = ((uint64_t)p.starts[s] << 20) + (uint64_t)round * 977 + 1;
                M68k c = {};
                for (int i = 0; i < 8; i++)
                {
                    c.d[i] = Rnd() << 16 ^ Rnd();
                    if (Rnd() & 1)
                        c.d[i] &= 0xFE;
                    c.a[i] = ((Rnd() << 8 ^ Rnd()) & 0xFFFFFFFE) | 0x800000;
                }
                c.other_sp = 0x700000 + (Rnd() & 0xFFFE);
                m68k_set_sr(&c, (Rnd() & 0x001F) | (Rnd() & 3 ? 0x2000 : 0) | (Rnd() & 7) << 8);
                c.pc = p.starts[s];
                const uint8_t* m = a.bus.mem + c.pc;
                c.ird = (uint16_t)(m[0] << 8 | m[1]);
                c.irc = (uint16_t)(m[2] << 8 | m[3]);
                if (round % 4 == 3) // now and then it writes over itself
                    for (int i = 0; i < 7; i++)
                        if (Rnd() & 1)
                            c.a[i] = p.base + Rnd() % (2 * p.word_count) & ~1u;
                a.cpu = b.cpu = c;
                a.cpu.user = &a.bus;
                b.cpu.user = &b.bus;
                a.changed = b.changed = false;
                for (Side* side : {&a, &b})
                {
                    side->bus.code_first = p.base;
                    side->bus.code_end = p.base + 2 * p.word_count + 2;
                }
                // short turns of random length, sometimes with an interrupt at the end of one
                for (int turn = 0; turn < 24; turn++)
                {
                    uint32_t len = 1 + Rnd() % (round & 1 ? 400 : 30), irq = Rnd() % 12 == 0 ? 1 + Rnd() % 7 : 0;
                    for (Side* side : {&a, &b})
                    {
                        side->bus.count = 0;
                        side->cpu.limit = side->cpu.cycles + len;
                        side->cpu.irq = (uint8_t)irq;
                        side->cpu.irq_nmi = irq == 7;
                        RunChunk(*side, side == &b ? &p : nullptr);
                    }
                    runs++;
                    accesses += a.bus.count;
                    bool same = a.bus.count == b.bus.count;
                    for (uint32_t i = 0; same && i < a.bus.count; i++)
                        same = a.bus.log[i].addr == b.bus.log[i].addr &&
                               a.bus.log[i].at == b.bus.log[i].at && a.bus.log[i].data == b.bus.log[i].data &&
                               a.bus.log[i].fc == b.bus.log[i].fc && a.bus.log[i].write == b.bus.log[i].write &&
                               a.bus.log[i].bytes == b.bus.log[i].bytes;
                    M68k x = a.cpu, y = b.cpu;
                    x.user = y.user = nullptr;
                    if (!same || memcmp(x.d, y.d, sizeof x.d) || memcmp(x.a, y.a, sizeof x.a) || x.other_sp != y.other_sp ||
                        (!x.halted && (x.pc != y.pc || x.ird != y.ird || x.irc != y.irc)) || m68k_get_sr(&x) != m68k_get_sr(&y) ||
                        x.cycles != y.cycles || x.stopped != y.stopped || x.halted != y.halted)
                    {
                        char t[200];
                        snprintf(t, sizeof t, "program %06X start %06X round %d turn %d: %s; pc %X / %X, cycles %llu / %llu", p.base,
                                 p.starts[s], round, turn, same ? "registers differ" : "bus accesses differ", x.pc, y.pc,
                                 (unsigned long long)x.cycles, (unsigned long long)y.cycles);
                        Fail(t);
                        break;
                    }
                    const uint32_t end = p.base + 2 * p.word_count - 6;
                    if (!x.stopped && (x.pc == kEndLoop || x.pc == end) && Rnd() % 8)
                        break; // nothing new comes any more
                }
                if (b.changed || b.cpu.code_changed) // put the programs back
                {
                    own_code++;
                    if (memcmp(a.bus.mem + p.base, b.bus.mem + p.base, 2 * p.word_count) != 0)
                        Fail("a program that changed itself differs, " + std::to_string(p.base));
                    PutPrograms(a.bus.mem);
                    PutPrograms(b.bus.mem);
                }
            }
        if (memcmp(a.bus.mem, b.bus.mem, 1u << 24) != 0)
        {
            Fail("memory differs after program " + std::to_string(p.base));
            memcpy(b.bus.mem, a.bus.mem, 1u << 24);
        }
    }
    printf("recompiled against interpreted: %llu turns, %llu bus accesses, %llu entries into recompiled code, %llu "
           "single steps beside it, %llu runs changed their own program\n",
           (unsigned long long)runs, (unsigned long long)accesses, (unsigned long long)g_native, (unsigned long long)g_steps,
           (unsigned long long)own_code);
    if (g_native < 1000)
        Fail("recompiled code hardly ran");
    free(a.bus.mem);
    free(b.bus.mem);
}

// ---- special cases of the interpreter ----

static void TestSpecialCases()
{
    static TestBus bus;
    bus.mem = (uint8_t*)calloc(1, 1u << 24);
    if (!bus.mem)
        return Fail("no memory for the test");
    auto put = [](uint32_t a, std::initializer_list<uint32_t> words) {
        for (uint32_t w : words)
            bus.mem[a] = (uint8_t)(w >> 8), bus.mem[a + 1] = (uint8_t)w, a += 2;
    };
    auto start = [](uint32_t sr) {
        M68k c = {};
        c.user = &bus;
        c.s = 1;
        c.a[7] = 0x8000;
        m68k_set_sr(&c, sr);
        m68k_jump(&c, 0x4000);
        c.cycles = 0;
        return c;
    };
    auto word = [](uint32_t a) { return (uint32_t)(bus.mem[a] << 8 | bus.mem[a + 1]); };
    put(9 * 4, {0, 0x5000});  // trace
    put(8 * 4, {0, 0x5100});  // privilege
    put(33 * 4, {0, 0x5200}); // TRAP #1
    put(25 * 4, {0, 0x5300}); // interrupt level 1

    // STOP with the trace bit set doesn't wait: the trace handler runs, the way back is behind it
    put(0x4000, {0x4E72, 0xA700, 0x4E71});
    M68k c = start(0xA000);
    m68k_step(&c);
    if (c.pc != 0x5000 || c.stopped || word(0x7FFA) != 0xA700 || word(0x7FFE) != 0x4004)
        Fail("STOP while tracing");

    // An instruction that isn't allowed isn't traced; a TRAP is, from its handler
    put(0x4000, {0x4E72, 0x2700, 0x4E71});
    c = start(0x8000);
    c.other_sp = 0x8000;
    m68k_step(&c);
    if (c.pc != 0x5100 || c.a[7] != 0x7FFA)
        Fail("privilege violation while tracing");
    put(0x4000, {0x4E41, 0x4E71});
    c = start(0xA000);
    m68k_step(&c);
    if (c.pc != 0x5000 || c.a[7] != 0x7FF4 || word(0x7FF8) != 0x5200)
        Fail("TRAP while tracing");

    // STOP waits; an interrupt the mask lets through wakes it, and the way back is behind it
    put(0x4000, {0x4E72, 0x2000, 0x4E71});
    c = start(0x2700);
    m68k_step(&c);
    c.limit = 100;
    m68k_run(&c);
    if (!c.stopped || c.cycles != 100)
        Fail("STOP");
    c.irq = 1;
    m68k_step(&c);
    if (c.pc != 0x5300 || c.stopped || word(0x7FFE) != 0x4004 || c.ipl_mask != 1 || c.cycles != 144)
        Fail("an interrupt out of STOP");

    // An interrupt between two instructions takes 44 cycles: 6 idle, the PC's lower word, 4 to ask for
    // the vector, 4 idle, status, the PC's upper word, the vector, and the handler's first two words
    // with 2 idle between them. (BlastEm's 68000 stacks the status first and needs 10 fewer: compared
    // access by access with it, this is one of the places where the two part: tools/sega_test/expected.inc.)
    put(0x4000, {0x4E71, 0x4E71, 0x4E71});
    c = start(0x2000);
    c.irq = 1;
    bus.keep_log = 1;
    bus.count = 0;
    m68k_step(&c);
    bus.keep_log = 0;
    {
        static const struct { uint32_t at, addr, data, write; } want[] = {
            {6, 0x7FFE, 0x4000, 1}, {18, 0x7FFA, 0x2000, 1}, {22, 0x7FFC, 0, 1},      {26, 0x64, 0, 0},
            {30, 0x66, 0x5300, 0},  {34, 0x5300, 0, 0},      {40, 0x5302, 0, 0}};
        bool same = bus.count == std::size(want) && c.cycles == 44 && c.pc == 0x5300;
        for (uint32_t i = 0; same && i < bus.count; i++)
            same = bus.log[i].at == want[i].at && bus.log[i].addr == want[i].addr && bus.log[i].data == want[i].data &&
                   bus.log[i].write == want[i].write;
        if (!same)
            Fail("the order or the time of an interrupt's accesses");
    }

    // How long the instructions take that BlastEm's 68000 times differently; these are the numbers of
    // the published one-instruction tests (SingleStepTests/m68000)
    static const struct { std::initializer_list<uint32_t> code; uint32_t cycles; const char* name; } timed[] = {
        {{0x4EE8, 0x0010}, 10, "JMP d16(An)"},       {{0x4EF8, 0x6000}, 10, "JMP abs.w"},
        {{0x4EF9, 0, 0x6000}, 12, "JMP abs.l"},      {{0x4EA8, 0x0010}, 18, "JSR d16(An)"},
        {{0x4EB9, 0, 0x6000}, 20, "JSR abs.l"},      {{0x40D0}, 12, "MOVE SR,(An)"},
        {{0x40F9, 0, 0x6000}, 20, "MOVE SR,abs.l"},  {{0x013C, 0x0001}, 10, "BTST Dn,#"}};
    for (const auto& t : timed)
    {
        put(0x4000, t.code);
        c = start(0x2700);
        c.a[0] = 0x6000;
        m68k_step(&c);
        if (c.cycles != t.cycles)
            Fail(std::string("the time of ") + t.name + ": " + std::to_string(c.cycles));
    }

    // Reset: stack pointer and start from the first two longs, supervisor, no interrupts
    put(0, {0x0012, 0x3456, 0x0000, 0x4000});
    c = start(0x8000);
    c.halted = 1;
    m68k_reset(&c);
    if (c.halted || c.a[7] != 0x123456 || c.pc != 0x4000 || m68k_get_sr(&c) != 0x2700 || c.cycles != 40)
        Fail("reset");

    // After a double fault nothing but a reset helps, no interrupt either
    c = start(0x2000);
    c.halted = 1;
    c.irq = 1;
    c.limit = 100;
    m68k_run(&c);
    if (!c.halted || c.a[7] != 0x8000 || c.ipl_mask != 0 || c.cycles != 100)
        Fail("an interrupt after a double fault");
    free(bus.mem);
}

// ---- 3. the published tests ----

struct Reader
{
    const uint8_t *p, *end;
    bool ok = true;
    uint32_t U32()
    {
        uint32_t v = 0;
        if (end - p < 4)
            ok = false;
        else
            memcpy(&v, p, 4), p += 4;
        return v;
    }
    uint16_t U16()
    {
        uint16_t v = 0;
        if (end - p < 2)
            ok = false;
        else
            memcpy(&v, p, 2), p += 2;
        return v;
    }
    uint8_t U8() { return p < end ? *p++ : (ok = false, (uint8_t)0); }
};

struct OutsideState
{
    uint32_t r[19], ahead[2]; // d0-d7, a0-a6, usp, ssp, sr, pc
    std::vector<std::pair<uint32_t, uint16_t>> ram;
};

static OutsideState ReadState(Reader& in)
{
    OutsideState s;
    in.U32(), in.U32();
    for (uint32_t& v : s.r)
        v = in.U32();
    s.ahead[0] = in.U32(), s.ahead[1] = in.U32();
    for (uint32_t n = in.U32(); n && in.ok; n--)
    {
        uint32_t a = in.U32();
        s.ram.push_back({a & 0xFFFFFE, in.U16()});
    }
    return s;
}

static void TestFile(const char* path, TestBus& bus)
{
    FILE* f = fopen(path, "rb");
    if (!f)
        return Fail(std::string("can't open ") + path);
    std::vector<uint8_t> data;
    uint8_t buf[65536];
    for (size_t n; (n = fread(buf, 1, sizeof buf, f)) > 0;)
        data.insert(data.end(), buf, buf + n);
    fclose(f);
    Reader in{data.data(), data.data() + data.size()};
    // In the TRAPV file the first access after a trap is marked "supervisor" although the
    // processor is still in user mode; its README names these tests as doubtful.
    const bool trapv = strstr(path, "TRAPV") != nullptr;
    uint32_t bad = 0, count = (in.U32(), in.U32());
    for (uint32_t t = 0; t < count && in.ok; t++)
    {
        in.U32(), in.U32(), in.U32(), in.U32();
        uint32_t len = in.U32();
        std::string name;
        while (len-- && in.ok)
            name += (char)in.U8();
        OutsideState from = ReadState(in), to = ReadState(in);
        in.U32(), in.U32();
        uint32_t cycles = in.U32(), n = in.U32();
        std::vector<BusAccess> want;
        uint64_t at = 0;
        for (; n && in.ok; n--)
        {
            uint8_t kind = in.U8();
            uint32_t time = in.U32();
            if (kind) // 0: a pause
            {
                BusAccess e = {};
                e.at = at;
                e.fc = (uint8_t)in.U32();
                e.addr = in.U32();
                uint32_t v = in.U32(), upper = in.U32(), lower = in.U32();
                e.write = kind == 1;
                e.bytes = (uint8_t)(upper + lower);
                if (e.bytes == 1)
                {
                    e.addr = (e.addr & ~1u) | (lower ? 1 : 0);
                    v = v > 0xFF ? v >> 8 : v;
                }
                e.data = (uint16_t)v;
                if (kind < 4) // 4, 5: an address error; the access never reaches the bus
                    want.push_back(e);
            }
            at += time;
        }
        M68k c = {};
        c.user = &bus;
        memcpy(c.d, from.r, sizeof c.d);
        memcpy(c.a, from.r + 8, 7 * 4);
        c.s = (from.r[17] >> 13) & 1;
        c.a[7] = from.r[c.s ? 16 : 15];
        c.other_sp = from.r[c.s ? 15 : 16];
        m68k_set_sr(&c, from.r[17]);
        c.pc = from.r[18] - 4;
        c.ird = (uint16_t)from.ahead[0];
        c.irc = (uint16_t)from.ahead[1];
        for (auto& [a, v] : from.ram)
            bus.mem[a] = (uint8_t)(v >> 8), bus.mem[a + 1] = (uint8_t)v;
        bus.count = 0;
        m68k_handlers[m68k_handler_of[c.ird]](&c, c.ird);

        bool ok = !memcmp(c.d, to.r, sizeof c.d) && !memcmp(c.a, to.r + 8, 7 * 4) && c.a[7] == to.r[c.s ? 16 : 15] &&
                  c.other_sp == to.r[c.s ? 15 : 16] && m68k_get_sr(&c) == to.r[17] && c.pc + 4 == to.r[18] &&
                  c.ird == to.ahead[0] && c.irc == to.ahead[1] && c.cycles == cycles && bus.count == want.size();
        for (auto& [a, v] : to.ram)
            ok = ok && (bus.mem[a] << 8 | bus.mem[a + 1]) == v;
        for (size_t i = 0; ok && i < want.size(); i++)
        {
            const BusAccess &w = want[i], &g = bus.log[i];
            ok = w.at == g.at && w.addr == g.addr && w.data == g.data && w.write == g.write && w.bytes == g.bytes &&
                 (w.fc == g.fc || (trapv && i == 0));
        }
        for (auto* s : {&from, &to})
            for (auto& [a, v] : s->ram)
                bus.mem[a] = bus.mem[a + 1] = 0;
        if (!ok && ++bad == 1)
            Fail(std::string(path) + ": " + name);
    }
    if (!in.ok)
        Fail(std::string(path) + ": not a test file, or cut off");
    printf("%s: %u tests, %u failed\n", path, count, bad);
}

int main(int argc, char** argv)
{
    if (argc == 2 && !strcmp(argv[1], "--expected"))
        return TestExpected(true), 0;
    if (argc > 1)
    {
        TestBus bus = {};
        bus.mem = (uint8_t*)calloc(1, 1u << 24);
        bus.keep_log = 1;
        for (int i = 1; i < argc && bus.mem; i++)
            TestFile(argv[i], bus);
        free(bus.mem);
    }
    else
    {
        TestExpected(false);
        TestArithmetic();
        TestSpecialCases();
        TestRecompiled();
    }
    printf(g_failed ? "%d FAILED\n" : "all 68000 tests passed\n", g_failed);
    return g_failed ? 1 : 0;
}
