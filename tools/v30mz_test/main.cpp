// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_v30mz_test: checks the V30MZ (tools/v30mz, runtime/v30mz).
//
//   1. what instructions leave behind, against a table worked out by hand (results.h); MOV CS, interrupts, traps
//   2. recompiled code against the interpreter on made-up programs: same registers, flags, memory, bytes fetched
//      ahead, and the same accesses at the same moments, also when a program writes over itself
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "results.h"
#include "test_bus.h"
#include "v30mz/v30mz_blocks.h"
#include "v30mz_interp.inc" // made by tools/v30mz/gen_interp.py

struct TestProgram
{
    uint32_t segment, start;
    const uint8_t* bytes;
    uint32_t size;
    const uint16_t* starts;
    uint32_t start_count;
    const V30Block* blocks;
    uint32_t block_count;
};
#include "v30mz_programs.inc" // made by tools/v30mz_test/make_tests.py

static constexpr uint32_t kMemory = 1u << 20;
static int g_failed = 0;

static void Fail(const std::string& what)
{
    if (++g_failed <= 20)
        printf("FAILED: %s\n", what.c_str());
}
static void Check(bool ok, const char* what)
{
    if (!ok)
        Fail(what);
}

static uint64_t g_rng = 1;
static uint32_t Rnd()
{
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 7;
    g_rng ^= g_rng << 17;
    return (uint32_t)(g_rng >> 16);
}

// ---- 1. what instructions leave behind ----

struct Machine
{
    std::vector<uint8_t> mem = std::vector<uint8_t>(kMemory);
    std::unique_ptr<TestBus> bus{new TestBus()};
    V30 c = {};

    Machine() { bus->mem = mem.data(); }
    void Start()
    {
        for (uint32_t k = 0; k < bus->undo_count; k++)
            mem[bus->undo[k].addr] = 0;
        bus->undo_count = 0, bus->cart_word = 1;
        c = {};
        c.user = bus.get(), c.limit = 1000000;
        c.s[V30_CS] = 0x1000, c.ip = 0x0100, c.s[V30_SS] = 0x2000, c.r[V30_SP] = 0x0200, c.s[V30_DS] = 0x3000, c.s[V30_ES] = 0x4000;
        c.md = 1;
        c.quiet_irq = c.quiet_trap = ~0ull;
    }
    void Put(uint32_t at, std::initializer_list<int> bytes)
    {
        for (int v : bytes)
            tb_poke(&c, at++, (uint32_t)v);
    }
    void Fetch() // the queue is full, and the clock at 0
    {
        v30_flush(&c);
        v30_idle(&c, 40);
        c.cycles = 0;
    }
    uint32_t Word(uint32_t at) const { return mem[at] | mem[at + 1] << 8; }
};

static const char kFlags[] = "CPAZSTIDO";
static uint8_t* FlagOf(V30* c, int k)
{
    uint8_t* const at[9] = {&c->cf, &c->pf, &c->af, &c->zf, &c->sf, &c->tf, &c->intf, &c->df, &c->of};
    return at[k];
}
static uint16_t* RegisterOf(V30* c, const std::string& name)
{
    static const char* const names[13] = {"ax", "cx", "dx", "bx", "sp", "bp", "si", "di", "es", "cs", "ss", "ds", "ip"};
    for (int k = 0; k < 13; k++)
        if (name == names[k])
            return k < 8 ? &c->r[k] : k < 12 ? &c->s[k - 8] : &c->ip;
    Fail("results.h names " + name);
    return &c->ip;
}

// Takes "ax=1 @30000=2 f=C" apart: registers and flags go into c, words into the list.
struct Word
{
    uint32_t at, value;
};
static std::vector<Word> Read(const char* text, V30* c)
{
    std::vector<Word> words;
    std::string s = text;
    for (size_t at = 0, end; at < s.size(); at = end + 1)
    {
        end = s.find(' ', at);
        if (end == std::string::npos)
            end = s.size();
        const std::string one = s.substr(at, end - at), name = one.substr(0, one.find('=')), value = one.substr(one.find('=') + 1);
        const uint32_t v = (uint32_t)strtoul(value.c_str(), nullptr, 16);
        if (name == "f")
            for (int k = 0; k < 9; k++)
                *FlagOf(c, k) = value.find(kFlags[k]) != std::string::npos;
        else if (name[0] == '@')
            words.push_back({(uint32_t)strtoul(name.c_str() + 1, nullptr, 16), v});
        else
            *RegisterOf(c, name) = (uint16_t)v;
    }
    return words;
}

static void TestResults(Machine& m)
{
    V30* c = &m.c;
    for (const Result& t : results)
    {
        m.Start();
        int size = 0;
        for (const char* p = t.bytes; *p; p += p[2] ? 3 : 2)
            m.Put(0x10100 + (uint32_t)size++, {(int)strtoul(std::string(p, 2).c_str(), nullptr, 16)});
        for (const Word& w : Read(t.before, c))
            m.Put(w.at, {(int)(w.value & 0xFF), (int)(w.value >> 8)});
        m.Fetch();
        V30 want = *c;
        want.ip = (uint16_t)(want.ip + size);
        const std::vector<Word> words = Read(t.after, &want);
        const uint32_t before = m.bus->undo_count;
        do
            v30_step(c);
        while (c->repeating);

        std::string bad;
        if (memcmp(c->r, want.r, sizeof c->r) || memcmp(c->s, want.s, sizeof c->s) || c->ip != want.ip)
            bad += " registers";
        if (v30_get_flags(c) != v30_get_flags(&want))
            bad += " flags";
        if (c->cycles != (uint64_t)t.clocks)
            bad += " clocks";
        for (const Word& w : words)
            if (m.Word(w.at) != w.value)
                bad += " memory";
        for (uint32_t k = before; k < m.bus->undo_count; k++)
        {
            bool named = false;
            for (const Word& w : words)
                named |= m.bus->undo[k].addr - w.at < 2;
            if (!named)
                bad += " wrote elsewhere";
        }
        if (!bad.empty())
        {
            char s[300];
            snprintf(s, sizeof s, "%s:%s; ax %04X cx %04X dx %04X bx %04X sp %04X bp %04X si %04X di %04X cs:ip %04X:%04X flags %04X clocks %d", t.text,
                     bad.c_str(), c->r[0], c->r[1], c->r[2], c->r[3], c->r[4], c->r[5], c->r[6], c->r[7], c->s[1], c->ip, v30_get_flags(c), (int)c->cycles);
            Fail(s);
        }
    }

    // the sixteen conditions in every state of the flags they look at: bit n of a mask is state n (1 C, 2 Z, 4 S, 8 O, 16 P)
    for (int state = 0; state < 32; state++)
        for (int cond = 0; cond < 16; cond++)
        {
            const bool cf = state & 1, z = state & 2, s = state & 4, o = state & 8, p = state & 16;
            const bool yes[8] = {o, cf, z, cf || z, s, p, s != o, z || s != o};
            m.Start();
            m.Put(0x10100, {0x70 | cond, 0x20});
            c->cf = cf, c->zf = z, c->sf = s, c->of = o, c->pf = p;
            m.Fetch();
            v30_step(c);
            Check(c->ip == (yes[cond >> 1] != (cond & 1) ? 0x122 : 0x102), "conditional jump");
        }

    m.Start(), m.Put(0x10100, {0xEF}), c->r[V30_DX] = 0x12, c->r[V30_AX] = 0xABCD, m.Fetch(); // OUT DX,AX
    v30_step(c);
    Check(m.bus->last_port == 0x12 && m.bus->last_out == 0xABCD && c->cycles == 5, "OUT");

    // MOV CS,AX: the next instruction still comes from the old segment, the jump behind it goes to the new one
    m.Start(), m.Put(0x10100, {0x8E, 0xC8, 0xB3, 0x77, 0xEB, 0x10}), m.Put(0x50102, {0xB3, 0x11}), c->r[V30_AX] = 0x5000, m.Fetch();
    v30_step(c), v30_step(c);
    Check(c->s[V30_CS] == 0x5000 && c->r[V30_BX] == 0x77 && !v30_can_enter(c), "MOV CS: the next instruction");
    v30_step(c);
    Check(c->ip == 0x116 && c->q_cs == 0x5000 && v30_code_addr(c) == 0x50116 && v30_can_enter(c), "MOV CS: the next jump");

    // interrupts: not without IF, not right behind STI, out of HLT, and a repeated instruction starts again from its prefixes
    m.Start(), m.Put(0x10100, {0xFB, 0x90, 0x90}), m.Put(0x20, {0x34, 0x12, 0x00, 0x60}), m.bus->vector = 8, c->irq = 1, m.Fetch();
    v30_step(c), v30_step(c);
    Check(c->ip == 0x102 && c->intf, "STI: one more instruction");
    Check(!v30_can_enter(c), "compiled code while an interrupt waits");
    m.Put(0x61234, {0x90});
    v30_step(c);
    Check(c->s[V30_CS] == 0x6000 && c->ip == 0x1235 && !c->intf && m.Word(0x201FA) == 0x102 && m.Word(0x201FE) == 0xF202, "interrupt");
    m.Start(), m.Put(0x10100, {0xF4, 0x43}), m.Fetch(); // (the byte behind HLT is in the queue already: it is put there first)
    v30_step(c);
    c->limit = c->cycles + 100;
    v30_step(c);
    Check(c->halted && c->ip == 0x101 && c->cycles == c->limit, "HLT waits");
    c->irq = 1;
    v30_step(c);
    Check(!c->halted && c->r[V30_BX] == 1, "HLT ends without IF too");
    m.Start(), m.Put(0x10100, {0x26, 0xF3, 0xA4}), m.Put(0x20, {0x34, 0x12, 0x00, 0x60}), c->r[V30_CX] = 5, c->intf = 1, m.Fetch();
    v30_step(c), v30_step(c);
    c->irq = 1;
    v30_step(c);
    Check(c->r[V30_CX] == 3 && m.Word(0x201FA) == 0x100 && !c->repeating && !c->prefixes && !c->rep && !c->over, "interrupt between two rounds");

    // traps: after every instruction, but not after the one that asked for them
    m.Start(), m.Put(0x10100, {0x9D, 0x43, 0x43}), m.Put(0x20200, {0x00, 0x81}), m.Put(0x4, {0x34, 0x12, 0x00, 0x60}), m.Fetch();
    v30_step(c);
    Check(c->ip == 0x101 && c->tf, "POPF sets the trap flag");
    v30_step(c);
    Check(c->r[V30_BX] == 1 && c->s[V30_CS] == 0x6000 && c->ip == 0x1234 && !c->tf && m.Word(0x201FC) == 0x102, "trap");

    // POP SS and MOV SS keep the next instruction together with them: SP is about to follow
    m.Start(), m.Put(0x10100, {0x17, 0x43, 0x43}), m.Put(0x20200, {0x00, 0x20}), m.Put(0x20, {0x34, 0x12, 0x00, 0x60}), m.bus->vector = 8;
    c->intf = 1, m.Fetch();
    v30_step(c);
    c->irq = 1;
    v30_step(c);
    Check(c->r[V30_BX] == 1 && c->ip == 0x102, "POP SS: one more instruction before an interrupt");
    v30_step(c);
    Check(c->s[V30_CS] == 0x6000 && m.Word(0x201FC) == 0x102, "POP SS: then the interrupt");
    m.Start(), m.Put(0x10100, {0x8E, 0xD0, 0x43}), m.Put(0x4, {0x34, 0x12, 0x00, 0x60}), c->r[V30_AX] = 0x2000, c->tf = 1, m.Fetch();
    v30_step(c);
    Check(c->ip == 0x102 && c->tf, "MOV SS: no trap behind it");
    v30_step(c);
    Check(c->r[V30_BX] == 1 && c->s[V30_CS] == 0x6000 && m.Word(0x201FA) == 0x103, "MOV SS: a trap behind the next one");

    // a trap comes after every round of a repeated instruction; it saves the place behind the prefixes, as MesenCE does
    m.Start(), m.Put(0x10100, {0xF3, 0xA4}), m.Put(0x4, {0x34, 0x12, 0x00, 0x60}), c->r[V30_CX] = 3, c->tf = 1, m.Fetch();
    v30_step(c);
    Check(c->r[V30_CX] == 2 && c->s[V30_CS] == 0x6000 && m.Word(0x201FA) == 0x101 && !c->repeating && !c->rep, "trap between two rounds");

    // a division shows the overflow of the last multiplication once more
    m.Start(), m.Put(0x10100, {0xF6, 0xE3, 0xF6, 0xF3}), c->r[V30_AX] = 0x10, c->r[V30_BX] = 0x20, m.Fetch(); // MUL BL, DIV BL
    v30_step(c);
    c->cf = c->of = 0;
    v30_step(c);
    Check(c->r[V30_AX] == 0x10 && c->cf && c->of, "DIV after a product that doesn't fit");

    // time: behind a jump the chip waits until two bytes are there (a clock each here), then uses one. Asleep it goes on fetching
    m.Start(), m.Put(0x10100, {0xEB, 0x00, 0x43, 0x43}), m.Fetch();
    v30_step(c);
    const uint64_t jumped = c->cycles;
    v30_step(c);
    Check(c->r[V30_BX] == 1 && c->cycles == jumped + 3, "time behind a jump");
    m.Start(), m.Put(0x10100, {0xF4}), v30_flush(c);
    v30_step(c);
    Check(c->q_size < 16, "HLT with bytes still to fetch");
    c->limit = c->cycles + 100;
    v30_step(c);
    Check(c->halted && c->q_size == 16 && c->cycles == c->limit, "bytes are fetched while asleep");

    // a program that writes over its own next bytes runs the old ones if they were fetched already (MesenCE's queue holds
    // the bytes, WsCpuPrefetch.cpp); after a jump it sees the new ones. MOV byte CS:[0106],43h, then NOP there, not INC BX
    m.Start(), m.Put(0x10100, {0x2E, 0xC6, 0x06, 0x06, 0x01, 0x43, 0x90}), m.Fetch();
    v30_step(c), v30_step(c);
    Check(m.mem[0x10106] == 0x43 && c->r[V30_BX] == 0 && c->ip == 0x107, "code written over after it was fetched");
    c->ip = 0x106, v30_flush(c);
    v30_step(c);
    Check(c->r[V30_BX] == 1, "code written over, fetched again");
    // a round of REP with a full queue: the last byte fetched (16 on, INC BX here) makes room for the instruction's own byte
    m.Start(), m.Put(0x10100, {0xF3, 0xA4}), m.Put(0x10111, {0x43}), c->r[V30_CX] = 3, m.Fetch();
    do
        v30_step(c);
    while (c->repeating);
    Check(c->r[V30_CX] == 0 && c->r[V30_BX] == 0 && c->ip == 0x102, "REP puts its own byte back in a full queue");

    // more prefixes than a byte can count; and nothing but prefixes, all through the segment: the step comes back when it
    // has read 65536 (16 were there already, and one more has to be)
    m.Start(), m.Put(0x20, {0x34, 0x12, 0x00, 0x60}), m.bus->vector = 8;
    for (uint32_t k = 0; k < 300; k++)
        m.Put(0x10100 + k, {0x26});
    m.Put(0x10100 + 300, {0xF3, 0xA4}), c->r[V30_CX] = 5, c->intf = 1, m.Fetch();
    v30_step(c);
    c->irq = 1;
    v30_step(c);
    Check(c->r[V30_CX] == 4 && m.Word(0x201FA) == 0x100, "interrupt behind 301 prefixes");
    m.Start();
    memset(&m.mem[0x10000], 0x26, 0x10000);
    m.Fetch();
    v30_step(c);
    Check(c->ip == 0x100 && c->cycles == 0x10000 - 16 + 1 && !c->prefixes && !c->over && !c->rep, "a segment full of prefixes");
    memset(&m.mem[0x10000], 0, 0x10000);
}

// ---- 2. recompiled code against the interpreter ----

struct Side
{
    V30 cpu;
    std::unique_ptr<TestBus> bus{new TestBus()};
    std::vector<uint8_t> mem;
    bool changed; // the program in memory isn't what it was any more
};
static uint64_t g_native = 0, g_steps = 0;

static uint32_t Crc32(const std::vector<uint8_t>& mem, uint32_t at, uint32_t n)
{
    uint32_t crc = ~0u;
    while (n--)
    {
        crc ^= mem[at++ & (kMemory - 1)];
        for (int k = 0; k < 8; k++)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1)));
    }
    return ~crc;
}

static void RunTurn(Side& s, const TestProgram* p)
{
    V30* c = &s.cpu;
    if (!p)
        return v30_run(c);
    while (c->cycles < c->limit)
    {
        const V30Block* b = nullptr;
        if (c->code_changed)
        {
            c->code_changed = 0;
            s.changed = true;
        }
        if (v30_can_enter(c))
            for (uint32_t k = 0; k < p->block_count && !b; k++)
                if (v30_is_at(c, &p->blocks[k]))
                    b = &p->blocks[k];
        if (b && s.changed && Crc32(s.mem, b->first, b->size) != b->crc)
            b = nullptr;
        if (b)
            b->run(c), g_native++;
        else
            v30_step(c), g_steps++;
    }
}

static uint16_t Value()
{
    static const uint16_t edge[] = {0, 1, 2, 0x7F, 0x80, 0xFF, 0x100, 0x7FFF, 0x8000, 0x8001, 0xFFFF, 0xFFFE};
    const uint32_t k = Rnd() % 5;
    return k == 0 ? edge[Rnd() % 12] : k == 1 ? (uint16_t)(Rnd() % 40) : (uint16_t)Rnd();
}

static void TestRecompiled()
{
    Side a, b; // a: interpreter only; b: recompiled code where there is some
    a.mem.resize(kMemory);
    for (uint8_t& v : a.mem)
        v = (uint8_t)Rnd();
    for (uint32_t k = 0; k < 0x400; k += 4) // every interrupt comes straight back
        a.mem[k] = 0x00, a.mem[k + 1] = 0x05, a.mem[k + 2] = a.mem[k + 3] = 0;
    a.mem[0x500] = 0xCF;
    uint64_t turns = 0, accesses = 0, own_code = 0;
    for (const TestProgram& p : programs)
    {
        const uint32_t base = (p.segment << 4) + p.start;
        memcpy(&a.mem[base], p.bytes, p.size);
        b.mem = a.mem;
        a.bus->mem = a.mem.data(), b.bus->mem = b.mem.data();
        a.bus->undo_count = b.bus->undo_count = 0;
        for (uint32_t k = 0; k < p.block_count; k++)
            if (Crc32(a.mem, p.blocks[k].first, p.blocks[k].size) != p.blocks[k].crc)
                Fail("a block's CRC doesn't match its program");
        for (uint32_t s = 0; s < p.start_count; s++)
            for (uint32_t round = 0; round < 60; round++)
            {
                g_rng = ((uint64_t)p.starts[s] << 20) + round * 977 + 1 + (uint64_t)(&p - programs) * 77777;
                V30 c = {};
                for (uint16_t& r : c.r)
                    r = Value();
                for (uint16_t& v : c.s)
                    v = Rnd() % 3 ? (uint16_t)Rnd() : (uint16_t)(Rnd() & 0xFFF);
                if (Rnd() % 4)
                    c.r[V30_CX] = (uint16_t)(Rnd() % 12);
                v30_put_flags(&c, Rnd() % 8 ? Rnd() & ~0x100u : Rnd());
                c.mul_of = Rnd() & 1, c.color = Rnd() & 1;
                c.s[V30_CS] = (uint16_t)p.segment, c.ip = p.starts[s];
                if (round % 6 == 5) // now and then it writes over itself
                {
                    c.s[V30_DS] = c.s[V30_ES] = c.s[V30_SS] = (uint16_t)p.segment;
                    for (int k = 2; k < 8; k++)
                        c.r[k] = (uint16_t)(p.start + Rnd() % p.size);
                }
                c.quiet_irq = c.quiet_trap = ~0ull;
                const uint32_t kind = Rnd();
                const int ahead = (int)(Rnd() % 24);
                for (Side* side : {&a, &b})
                {
                    side->cpu = c;
                    side->cpu.user = side->bus.get();
                    side->changed = false;
                    side->bus->cart_word = kind & 1, side->bus->slow_cart = kind >> 1 & 1, side->bus->slow_save = kind >> 2 & 1;
                    side->bus->vector = (uint8_t)(kind >> 8);
                    side->bus->code_first = base, side->bus->code_end = base + p.size;
                    v30_flush(&side->cpu);
                    v30_idle(&side->cpu, (uint32_t)ahead);
                }
                bool wrote = false;
                for (int turn = 0; turn < 24; turn++) // short turns, sometimes with an interrupt asked for
                {
                    const uint32_t at = v30_code_addr(&a.cpu);
                    if (at - base >= p.size && at != 0x500) // a jump led out of the program
                        break;
                    const uint32_t len = 1 + Rnd() % (round & 1 ? 400 : 30), irq = Rnd() % 12 == 0;
                    for (Side* side : {&a, &b})
                    {
                        side->bus->count = side->bus->sum = 0;
                        side->cpu.limit = side->cpu.cycles + len;
                        side->cpu.irq = (uint8_t)irq;
                        RunTurn(*side, side == &b ? &p : nullptr);
                    }
                    turns++;
                    accesses += a.bus->count;
                    wrote |= b.changed || b.cpu.code_changed;
                    V30 x = a.cpu, y = b.cpu;
                    x.user = y.user = nullptr;
                    x.code_changed = y.code_changed = 0;
                    const bool same = a.bus->count == b.bus->count && a.bus->sum == b.bus->sum;
                    if (!same || memcmp(&x, &y, sizeof x))
                    {
                        char t[200];
                        snprintf(t, sizeof t, "program %d start %04X round %u turn %d: %s; cs:ip %04X:%04X / %04X:%04X, clocks %llu / %llu",
                                 (int)(&p - programs), p.starts[s], round, turn, same ? "registers" : "accesses", x.s[1], x.ip, y.s[1], y.ip,
                                 (unsigned long long)x.cycles, (unsigned long long)y.cycles);
                        Fail(t);
                        break;
                    }
                }
                own_code += wrote;
                for (Side* side : {&a, &b}) // both from the same picture again
                {
                    if (side->bus->undo_count == 1 << 16)
                        Fail("too many writes to take back");
                    while (side->bus->undo_count)
                    {
                        const auto& u = side->bus->undo[--side->bus->undo_count];
                        side->mem[u.addr] = u.was;
                    }
                }
            }
        if (a.mem != b.mem)
            Fail("memory differs after a program");
    }
    printf("recompiled against interpreted: %llu turns, %llu accesses, %llu entries into recompiled code, %llu single steps beside it, "
           "%llu runs changed their own program\n",
           (unsigned long long)turns, (unsigned long long)accesses, (unsigned long long)g_native, (unsigned long long)g_steps,
           (unsigned long long)own_code);
    if (g_native < 1000 || own_code < 100)
        Fail("recompiled code, or code that changes itself, hardly ran");
}

int main()
{
    Machine m;
    TestResults(m);
    TestRecompiled();
    printf(g_failed ? "%d FAILED\n" : "all V30MZ tests passed\n", g_failed);
    return g_failed ? 1 : 0;
}
