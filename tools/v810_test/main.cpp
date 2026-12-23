// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_v810_test: checks the V810 (tools/v810, runtime/v810).
//
//   1. arithmetic, floats and bit strings against plain, slow versions of them
//   2. exceptions, interrupts and the address trap, step by step
//   3. what each instruction leaves behind, against a table worked out by hand (results.h)
//   4. recompiled code against the interpreter on made-up programs: same registers, same memory, the
//      same bus accesses at the same moments, also when a program writes over itself
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "results.h"
#include "test_bus.h"
static uint32_t g_cache = 0; // what was last written to CHCW
#define V810_CACHE(c, v) (g_cache = (v))
#include "v810/v810_blocks.h"
#include "v810_interp.inc" // made by tools/v810/gen_interp.py

struct TestProgram
{
    uint32_t base;
    const uint16_t* halves;
    uint32_t half_count;
    const uint32_t* starts;
    uint32_t start_count;
    const V810Block* blocks;
    uint32_t block_count;
};
#include "v810_programs.inc" // made by tools/v810_test/make_tests.py

static constexpr size_t kMemory = 1u << 24;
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
// Numbers that find mistakes: small ones, edges, single bits, anything.
static uint32_t Odd32()
{
    static const uint32_t edge[] = {0, 1, 2, 0x7FFFFFFF, 0x80000000, 0x80000001, 0xFFFFFFFF, 0xFFFFFFFE, 0xFFFF, 0x10000};
    switch (Rnd() % 4)
    {
    case 0: return edge[Rnd() % 10];
    case 1: return 1u << (Rnd() & 31);
    case 2: return (uint32_t)((int32_t)(Rnd() % 200) - 100);
    default: return Rnd() << 16 ^ Rnd();
    }
}

// ---- 1. arithmetic ----

static void TestWholeNumbers()
{
    V810 c = {};
    for (int i = 0; i < 400000; i++)
    {
        const uint32_t a = Odd32(), b = Odd32();
        const int64_t sa = (int32_t)a, sb = (int32_t)b;
        auto flags = [&](uint32_t v, bool cy, bool ov, const char* what) {
            if (c.z != (v == 0) || c.s != (v >> 31) || c.cy != cy || c.ov != ov)
                Fail(std::string(what) + ": flags");
        };
        uint32_t v = v810_add(&c, a, b);
        Check(v == (uint32_t)(sa + sb), "add");
        flags(v, (uint64_t)a + b > 0xFFFFFFFF, sa + sb != (int32_t)v, "add");
        v = v810_sub(&c, a, b);
        Check(v == (uint32_t)(sa - sb), "sub");
        flags(v, a < b, sa - sb != (int32_t)v, "sub");
        // the 16 conditions after a comparison mean what their names say
        Check(v810_condition(&c, 1) == (a < b) && v810_condition(&c, 3) == (a <= b) && v810_condition(&c, 6) == (sa < sb) &&
                  v810_condition(&c, 7) == (sa <= sb) && v810_condition(&c, 2) == (a == b) && v810_condition(&c, 11) == (a > b) &&
                  v810_condition(&c, 14) == (sa >= sb) && v810_condition(&c, 15) == (sa > sb) && v810_condition(&c, 5) == 1 &&
                  v810_condition(&c, 13) == 0,
              "conditions");

        const uint32_t n = b & 31;
        uint32_t l = a, r = a, ar = a;
        bool cl = false, cr = false;
        for (uint32_t k = 0; k < n; k++)
        {
            cl = l >> 31, l <<= 1;
            cr = r & 1, r >>= 1;
            ar = ar >> 1 | (ar & 0x80000000);
        }
        v = v810_shl(&c, a, b);
        Check(v == l, "shl"), flags(l, cl, false, "shl");
        v = v810_shr(&c, a, b);
        Check(v == r, "shr"), flags(r, cr, false, "shr");
        v = v810_sar(&c, a, b);
        Check(v == ar, "sar"), flags(ar, cr, false, "sar");

        v = v810_mul(&c, a, b);
        Check(v == (uint32_t)(sa * sb) && c.r[30] == (uint32_t)((uint64_t)(sa * sb) >> 32) && c.ov == (sa * sb != (int32_t)v), "mul");
        v = v810_mulu(&c, a, b);
        Check(v == (uint32_t)((uint64_t)a * b) && c.r[30] == (uint32_t)((uint64_t)a * b >> 32) && c.ov == (c.r[30] != 0), "mulu");
        if (b)
        {
            v = v810_div(&c, a, b);
            Check((int64_t)v == (int64_t)(uint32_t)(sa / sb) && c.r[30] == (uint32_t)(sa % sb) && c.ov == (sa / sb != (int32_t)v), "div");
            v = v810_divu(&c, a, b);
            Check(v == a / b && c.r[30] == a % b && !c.ov, "divu");
        }
        uint32_t back = 0;
        for (int k = 0; k < 32; k++)
            back |= (a >> k & 1) << (31 - k);
        Check(v810_reverse(a) == back, "rev");
    }
}

static float AsFloat(uint32_t v)
{
    float f;
    memcpy(&f, &v, 4);
    return f;
}
static uint32_t AsBits(float f)
{
    uint32_t v;
    memcpy(&v, &f, 4);
    return v;
}

// What a float operation must give, from the PC's own doubles: `exact` is the result, right to 53
// bits, `left` what that is off by (only its being 0 or not counts).
static void WantFloat(double exact, double left, uint32_t code, uint32_t got, const V810& c, const char* what, uint32_t a, uint32_t b)
{
    const double big = std::ldexp(1.0, 200);
    float f = (float)exact;
    uint32_t want = AsBits(f), want_code = 0, bits = 0;
    if ((double)f != exact || left != 0)
        bits |= V810_FPR;
    // too small, judged after rounding: rounded where there is room, then compared
    if (exact != 0 && std::fabs((double)(float)(exact * std::ldexp(1.0, 60))) < std::ldexp(1.0, -66))
        want = AsBits(std::copysign(0.0f, f)), bits = V810_FUD | V810_FPR;
    if (std::isinf(f) || std::fabs(exact) > big)
    {
        want_code = 0xFF64;
        want = AsBits((float)std::ldexp(exact, -192));
        bits = V810_FOV | ((double)AsFloat(want) != std::ldexp(exact, -192) || left != 0 ? V810_FPR : 0);
    }
    if (code != want_code || got != want || c.psw != bits || c.s != (AsFloat(want) < 0) || c.cy != c.s || c.z != ((want & 0x7FFFFFFF) == 0) || c.ov)
    {
        char t[200];
        snprintf(t, sizeof t, "%s %08X %08X: got %08X code %X psw %X, want %08X %X %X", what, a, b, got, code, c.psw, want, want_code, bits);
        Fail(t);
    }
}

static uint32_t OddFloat(uint32_t near)
{
    switch (Rnd() % 6)
    {
    case 0: return v810_f_odd(near ^ 3) ? near : near ^ (Rnd() & 0x80000003); // cancels, or nearly
    case 1: return (Rnd() & 1) << 31;
    case 2: return (Rnd() & 1) << 31 | (1 + Rnd() % 254) << 23;                                       // powers of two
    case 3: return (Rnd() & 1) << 31 | (100 + Rnd() % 60) << 23 | ((Rnd() << 8 ^ Rnd()) & 0x7FFFFF); // everyday sizes
    case 4: return (Rnd() & 1) << 31 | ((Rnd() & 1) ? 1 + Rnd() % 3 : 254 - Rnd() % 3) << 23 | ((Rnd() << 8 ^ Rnd()) & 0x7FFFFF);
    default: return (Rnd() & 1) << 31 | (1 + Rnd() % 254) << 23 | ((Rnd() << 8 ^ Rnd()) & 0x7FFFFF);
    }
}

static void TestFloats()
{
    V810 c = {};
    uint32_t v = 0, code;
    for (int i = 0; i < 3000000; i++)
    {
        const uint32_t a = OddFloat(0x3F800000), b = OddFloat(a);
        const double x = AsFloat(a), y = AsFloat(b);
        const double sum = x + y, t = sum - x, rest = (x - (sum - t)) + (y - t); // sum + rest == x + y exactly
        c.psw = 0, code = v810_addf(&c, a, b, &v);
        WantFloat(sum, rest, code, v, c, "addf", a, b);
        const double dif = x - y, u = dif - x, rest2 = (x - (dif - u)) - (y + u);
        c.psw = 0, code = v810_subf(&c, a, b, &v);
        WantFloat(dif, rest2, code, v, c, "subf", a, b);
        c.psw = 0, code = v810_mulf(&c, a, b, &v);
        WantFloat(x * y, 0, code, v, c, "mulf", a, b);
        c.psw = 0;
        if (y != 0)
        {
            code = v810_divf(&c, a, b, &v);
            WantFloat(x / y, std::fma(x / y, y, -x), code, v, c, "divf", a, b);
        }
        else
        {
            v = 0x1234;
            code = v810_divf(&c, a, b, &v);
            Check(code == (x == 0 ? 0xFF70u : 0xFF68u) && c.psw == (x == 0 ? V810_FIV : V810_FZD) && v == 0x1234, "divf by 0");
        }
        c.psw = 0, code = v810_cmpf(&c, a, b);
        Check(!code && !c.psw && c.z == (x == y) && c.s == (x < y) && c.cy == c.s && !c.ov, "cmpf");

        for (int nearest = 0; nearest < 2; nearest++)
        {
            c.psw = 0;
            const uint32_t from = Rnd() & 1 ? a : (Rnd() & 1) << 31 | (125 + Rnd() % 35) << 23 | ((Rnd() << 8 ^ Rnd()) & 0x7FFFFF);
            const double w = AsFloat(from), whole = nearest ? std::nearbyint(w) : std::trunc(w);
            code = v810_f_to_word(&c, from, &v, nearest);
            if (whole > 2147483647.0 || whole < -2147483648.0)
                Check(code == 0xFF70 && c.psw == V810_FIV, "to word: too big");
            else
                Check(!code && v == (uint32_t)(int32_t)whole && c.psw == (whole != w ? V810_FPR : 0) && c.z == (v == 0) && c.s == v >> 31, "to word");
        }
        const uint32_t n = Odd32();
        c.psw = 0, code = v810_cvt_ws(&c, n, &v);
        WantFloat((double)(int32_t)n, 0, code, v, c, "cvt.ws", n, 0);
    }
    for (uint32_t odd : {0x7F800000u, 0xFF800000u, 0x7FC00000u, 0x7F800001u, 1u, 0x807FFFFFu})
        for (int side = 0; side < 2; side++)
        {
            const uint32_t a = side ? 0x3F800000 : odd, b = side ? odd : 0x3F800000;
            for (auto* f : {v810_addf, v810_subf, v810_mulf, v810_divf})
            {
                c.psw = 0, v = 0x1234;
                Check(f(&c, a, b, &v) == 0xFF60 && c.psw == V810_FRO && v == 0x1234, "float: refused operand");
            }
            c.psw = 0;
            Check(v810_cmpf(&c, a, b) == 0xFF60 && v810_cvt_sw(&c, odd, &v) == 0xFF60 && v810_trnc_sw(&c, odd, &v) == 0xFF60, "refused operand");
        }
}

static void TestBitStrings()
{
    auto bus = std::make_unique<TestBus>();
    std::vector<uint8_t> mem(kMemory), want(kMemory);
    bus->mem = mem.data();
    V810 c = {};
    c.user = bus.get();
    auto bit = [](const std::vector<uint8_t>& m, uint32_t base, int64_t k) { return m[(size_t)(base + (k >> 3))] >> (k & 7) & 1; };
    for (int i = 0; i < 60000; i++)
    {
        for (uint32_t k = 0x1000; k < 0x1080; k++)
            mem[k] = mem[k + 0x1000] = 0; // both sides below are filled again
        for (uint32_t k = 0x0FC0; k < 0x1080; k++)
            mem[k] = (uint8_t)Rnd(), mem[k + 0x1000] = (uint8_t)Rnd();
        const uint32_t len = Rnd() % 200, from = Rnd() & 31, to = Rnd() & 31, n = 8 + Rnd() % 8;
        c.r[30] = 0x1000 | (Rnd() & 3), c.r[27] = from | (Rnd() << 5), c.r[29] = 0x2000 | (Rnd() & 3), c.r[26] = to | (Rnd() << 5), c.r[28] = len;
        want = {};
        want.assign(mem.begin(), mem.begin() + 0x3000);
        for (uint32_t k = 0; k < len; k++)
        {
            const int s = bit(want, 0x1000, from + k) ^ (n >= 12), d = bit(want, 0x2000, to + k);
            const int v = (n & 3) == 0 ? d | s : (n & 3) == 1 ? d & s : (n & 3) == 2 ? d ^ s : s;
            uint8_t& at = want[0x2000 + (to + k) / 8];
            at = (uint8_t)((at & ~(1 << ((to + k) & 7))) | v << ((to + k) & 7));
        }
        const uint32_t psw = v810_get_psw(&c);
        while (!v810_bits(&c, n))
        {
        }
        Check(!memcmp(want.data(), mem.data(), want.size()), "bit string: contents");
        Check(c.r[28] == 0 && c.r[30] == 0x1000 + (from + len) / 32 * 4 && c.r[27] == (from + len) % 32 && c.r[29] == 0x2000 + (to + len) / 32 * 4 &&
                  c.r[26] == (to + len) % 32 && v810_get_psw(&c) == psw,
              "bit string: registers");

        // searches: mostly blank memory, so that they go far
        const uint32_t kind = Rnd() & 3, down = kind & 1, look = kind >> 1;
        memset(&mem[0x0FC0], look ? 0 : 0xFF, 0x100);
        for (int k = 0; k < 2; k++)
            mem[0x0FC0 + Rnd() % 0xC0] ^= (uint8_t)(1 << (Rnd() & 7));
        c.r[30] = 0x1000, c.r[27] = from, c.r[28] = len, c.r[29] = 7;
        int64_t at = from;
        uint32_t left = len, passed = 0, found = 0;
        while (left && !found)
        {
            found = (uint32_t)bit(mem, 0x1000, at) == look;
            if (found)
                at -= down ? -1 : 1; // it names the bit before, and still counts the one found
            else
                at += down ? -1 : 1, left--, passed++;
        }
        while (!v810_search(&c, kind))
        {
        }
        Check(c.z == !found && c.r[28] == left && c.r[29] == 7 + passed && (int64_t)(c.r[30] - 0x1000u) == (int64_t)(uint32_t)((at >> 5) * 4) &&
                  c.r[27] == (uint32_t)(at & 31),
              "bit search");
    }
}

// ---- 2. exceptions ----

static void TestExceptions()
{
    auto bus = std::make_unique<TestBus>();
    std::vector<uint8_t> mem(kMemory);
    bus->mem = mem.data();
    V810 c = {};
    c.user = bus.get();
    auto put = [&](uint32_t at, uint16_t h) { memcpy(&mem[at & 0xFFFFFF], &h, 2); };
    v810_reset(&c);
    Check(c.pc == 0xFFFFFFF0 && v810_get_psw(&c) == V810_NP, "reset");

    c.limit = 1000000;
    put(0x07000000, 0x6000 | 18); // TRAP 18
    put(0xFFFFFFB0, 0x6400);      // RETI
    v810_set_psw(&c, 5), c.pc = 0x07000000;
    v810_step(&c);
    Check(c.pc == 0xFFFFFFB0 && c.ecr == 0xFFF0FFB2 - 0xFFF00000 && c.eipc == 0x07000002 && c.eipsw == 5 && (c.psw & V810_EP), "trap");
    v810_step(&c);
    Check(c.pc == 0x07000002 && v810_get_psw(&c) == 5, "reti");

    // division by 0 inside a handler, then once more inside that one
    put(0x07000002, 0x09 << 10 | 1 << 5); // DIV r0, r1
    c.psw = V810_EP, c.r[1] = 77;
    v810_step(&c);
    Check(c.pc == 0xFFFFFFD0 && c.ecr >> 16 == 0xFF80 && c.fepc == 0x07000002 && (c.psw & V810_NP) && c.r[1] == 77, "second exception");
    c.pc = 0x07000002;
    v810_step(&c);
    uint32_t noted;
    memcpy(&noted, &mem[0], 4);
    Check(c.fatal && noted == 0xFFFFFF80, "third exception");
    c.irq = 5;
    v810_run(&c);
    Check(c.fatal && c.cycles == c.limit, "stays stopped");

    // interrupts: masked by level and ID; end HALT
    v810_reset(&c), c.irq = 0, c.cycles = 0;
    put(0x07000010, 0x6800);                          // HALT
    v810_set_psw(&c, 3u << 16 | V810_AE), c.pc = 0x07000010; // levels 3 and up
    c.adtre = 0x07000100;
    v810_step(&c);
    c.irq = 2 + 1;
    v810_step(&c);
    Check(c.halted && c.pc == 0x07000012, "halt, level too low");
    c.irq = 3 + 1, c.cycles = 0;
    v810_step(&c);
    Check(!c.halted && c.pc == 0xFFFFFE30 && c.eipc == 0x07000012 && (c.ecr & 0xFFFF) == 0xFE30 && c.psw >> 16 == 4 && (c.psw & V810_ID) &&
              !(c.psw & V810_AE),
          "interrupt");
    c.irq = 0;

    c.pc = c.adtre, v810_set_psw(&c, V810_AE);
    v810_step(&c);
    Check(c.pc == 0xFFFFFFC0 && c.eipc == 0x07000100 && !(c.psw & V810_AE), "address trap");

    put(0x07000020, 0x1B << 10);
    c.pc = 0x07000020, v810_set_psw(&c, 0);
    v810_step(&c);
    Check(c.pc == 0xFFFFFF90 && (c.ecr & 0xFFFF) == 0xFF90 && c.eipc == 0x07000020, "word that is no instruction");

    for (uint32_t n = 0; n < 32; n++)
        v810_ldsr(&c, n, 0xFFFFFFFF);
    Check(v810_stsr(&c, 5) == 0xFF3FF && v810_stsr(&c, 0) == 0xFFFFFFFE && v810_stsr(&c, 4) == (0xFF90 | (c.ecr & 0xFFFF0000)) &&
              v810_stsr(&c, 6) == 0x5346 && v810_stsr(&c, 7) == 0xE0 && v810_stsr(&c, 24) == 2 && v810_stsr(&c, 10) == 0,
          "system registers");
    Check(g_cache == 0xFFFFFFFF, "the console is told of CHCW");

    // ID and a running exception keep interrupts out, whatever their level
    for (uint32_t off : {V810_ID, V810_EP, V810_NP})
    {
        v810_reset(&c), v810_set_psw(&c, off), c.pc = 0x07000040, c.irq = 16;
        Check(!v810_interrupt(&c) && c.pc == 0x07000040, "interrupts are off");
    }
    c.irq = 0;

    // the second level: RETI goes back by FEPC, and the first level is as it was
    v810_reset(&c), v810_set_psw(&c, V810_NP | V810_EP | 3), c.pc = 0xFFFFFFB0;
    c.eipc = 0x07000100, c.eipsw = 1, c.fepc = 0x07000200, c.fepsw = V810_EP | 2, c.cycles = 0;
    v810_step(&c);
    Check(c.pc == 0x07000200 && v810_get_psw(&c) == (V810_EP | 2) && c.eipc == 0x07000100 && c.eipsw == 1 && c.cycles == 10, "reti, second level");
    v810_set_psw(&c, V810_EP | 5), c.pc = 0xFFFFFFB0;
    v810_step(&c);
    Check(c.pc == 0x07000100 && v810_get_psw(&c) == 1, "reti, first level");

    // a third exception writes down its cause, the status and the place
    put(0x07000050, 0x09 << 10 | 1 << 5); // DIV r0, r1
    v810_reset(&c), v810_set_psw(&c, V810_NP | V810_EP | 9), c.pc = 0x07000050, c.r[1] = 77;
    v810_step(&c);
    uint32_t third[3];
    memcpy(third, &mem[0], 12);
    Check(c.fatal && third[0] == 0xFFFFFF80 && third[1] == (V810_NP | V810_EP | 9) && third[2] == 0x07000050, "third exception: what it notes");
}

// ---- 3. what each instruction leaves behind ----

static void TestResults()
{
    auto bus = std::make_unique<TestBus>();
    std::vector<uint8_t> mem(kMemory);
    bus->mem = mem.data();
    V810 c = {}, was;
    static const uint8_t bytes[8] = {0x81, 0x82, 0x83, 0x84, 5, 6, 7, 8};
    auto word = [&](uint32_t at) {
        uint32_t v;
        memcpy(&v, &mem[at], 4);
        return v;
    };
    auto start = [&](uint16_t first, uint16_t second) {
        c = {};
        c.user = bus.get(), c.limit = 1000000, c.pc = kAt;
        for (uint32_t k = 1; k < 32; k++)
            c.r[k] = k * 0x01010101;
        memcpy(&mem[kAt & 0xFFFFFF], &first, 2), memcpy(&mem[(kAt & 0xFFFFFF) + 2], &second, 2);
        memcpy(&mem[0x1000], bytes, 8);
    };

    for (const Result& t : results)
    {
        start(t.first, t.second);
        c.r[6] = t.r6, c.r[7] = t.r7, c.r[30] = t.r30, v810_set_psw(&c, t.psw);
        was = c;
        v810_step(&c);
        was.r[7] = t.want7, was.r[30] = t.want30;
        if (memcmp(c.r, was.r, sizeof c.r) || v810_get_psw(&c) != t.want_psw || word(0x1000) != t.want_memory || word(0x1004) != 0x08070605 ||
            c.pc != t.want_pc || c.cycles != t.want_clocks)
        {
            char s[300];
            snprintf(s, sizeof s, "%s: r7 %08X r30 %08X psw %05X memory %08X pc %08X clocks %u, want %08X %08X %05X %08X %08X %u", t.text, c.r[7],
                     c.r[30], v810_get_psw(&c), word(0x1000), c.pc, (unsigned)c.cycles, t.want7, t.want30, t.want_psw, t.want_memory, t.want_pc,
                     t.want_clocks);
            Fail(s);
        }
        Check(c.halted == (t.first == RR(0x1A, 0, 0)), "only HALT halts");
    }

    // JAL is the one that sets r31
    start(RR(0x2B, 0, 0), 0x0010), was = c;
    v810_step(&c);
    was.r[31] = kAt + 4;
    Check(c.pc == kAt + 0x10 && !memcmp(c.r, was.r, sizeof c.r) && c.cycles == 5 && !v810_get_psw(&c), "JAL");

    // every branch with every state of the flags, forwards and as far back as it goes
    for (uint32_t cond = 0; cond < 16; cond++)
        for (uint32_t flags = 0; flags < 16; flags++)
            for (int far : {0x7E, -256})
            {
                start((uint16_t)(0x8000 | cond << 9 | (far & 0x1FE)), 0), v810_set_psw(&c, flags), was = c;
                v810_step(&c);
                const bool go = kConditions[cond] >> flags & 1;
                if (c.pc != (go ? kAt + (uint32_t)far : kAt + 2) || c.cycles != (go ? 3u : 1u) || v810_get_psw(&c) != flags || memcmp(c.r, was.r, sizeof c.r))
                    Fail("branch " + std::to_string(cond) + " with flags " + std::to_string(flags));
            }

    // system registers by number, both ways
    for (uint32_t n : {0u, 1u, 2u, 3u, 25u})
    {
        start(RR(0x1C, 7, (int)n), RR(0x1D, 8, (int)n));
        c.r[7] = 0x00012340 + n * 0x1000; // bits every one of them keeps
        v810_step(&c), v810_step(&c);
        const uint32_t held = n == 0 ? c.eipc : n == 1 ? c.eipsw : n == 2 ? c.fepc : n == 3 ? c.fepsw : c.adtre;
        Check(c.r[8] == c.r[7] && held == c.r[7] && c.cycles == 2, "LDSR and STSR");
    }

    // Time as Beetle VB counts it: the instruction cache, a jump into a word's second half, a load behind a load, a store
    // behind a store. `run` puts the halfwords at kAt and steps `steps` instructions; the answer is the clocks used.
    auto run = [&](std::initializer_list<uint16_t> halves, int steps, uint32_t chcw) {
        start(0, 0);
        uint32_t at = kAt & 0xFFFFFF;
        for (uint16_t h : halves)
            memcpy(&mem[at], &h, 2), at += 2;
        c.r[6] = 0x1000, c.chcw = chcw;
        for (int i = 0; i < steps; i++)
            v810_step(&c);
        return (unsigned)c.cycles;
    };
    const uint16_t kMov = RR(0x00), kLdb = RR(0x30), kLdw = RR(0x33), kStb = RR(0x34, 7, 6), kStw = RR(0x37, 7, 6);
    Check(run({kMov}, 1, 0) == 1, "time: cache off, two bytes cost nothing to fetch");
    Check(run({RR(0x2F), 0}, 1, 0) == 3, "time: cache off, the second half of a four-byte instruction costs 2");
    Check(run({kMov}, 1, 2) == 4, "time: cache on, a word that has to come in costs 3");
    {
        // MOV, MOV at kAt (one word, cache line 0x20), then at kAt + 6 an LDSR to CHCW
        Check(run({kMov, kMov, kMov, RR(0x1C, 7, 24)}, 2, 2) == 5, "time: cache on, the rest of a word that came in is free");
        c.pc = kAt, c.cycles = 0, v810_step(&c);
        Check(c.cycles == 1, "time: cache on, the same word again is free");
        c.pc = kAt + 6, c.r[7] = 0x20u << 20 | 1u << 8 | 3u; // clear 1 line from line 0x20, cache stays on
        v810_step(&c);
        c.pc = kAt, c.cycles = 0, v810_step(&c);
        Check(c.cycles == 4, "time: a cleared line has to come in again");
    }
    run({0, RR(0x2F), 0}, 0, 2), c.pc = kAt + 2, v810_step(&c); // MOVHI at kAt + 2: its halves lie in two words
    Check(c.cycles == 7, "time: cache on, an instruction over two words: both come in");
    Check(run({(uint16_t)(0x8000 | 5 << 9 | 0x7E)}, 1, 2) == 7, "time: cache on, a jump to a word's second half costs one more");
    Check(run({(uint16_t)(0x8000 | 5 << 9 | 0x7C)}, 1, 2) == 6, "time: cache on, a jump to a word's first half doesn't");
    Check(run({(uint16_t)(0x8000 | 5 << 9 | 0x7E)}, 1, 0) == 3, "time: cache off, a jump costs the same anywhere");
    Check(run({kLdb, 0, kLdb, 0}, 2, 0) == 9, "time: LD.B behind LD.B: 5, then 4");
    Check(run({kLdw, 0, kLdw, 0}, 2, 0) == 13, "time: LD.W behind LD.W: 7, then 6");
    Check(run({kStb, 0, kStb, 0}, 2, 0) == 7, "time: ST.B behind ST.B: 3, then 4");
    Check(run({kStw, 0, kStw, 0}, 2, 0) == 9, "time: ST.W behind ST.W: 3, then 6");
    Check(run({RR(0x08), kLdb, 0}, 2, 0) == 16, "time: LD.B behind MUL: 13, then 3");
    Check(run({RR(0x1C, 7, 5), kLdb, 0}, 2, 0) == 6, "time: LD.B behind LDSR: 1, then 5");
    // a load starts early only behind multiplication, division and the float group (Beetle's lastop -1)
    Check(run({RR(0x09), kLdb, 0}, 2, 0) == 41, "time: early load: LD.B behind DIV: 38, then 3");
    Check(run({RR(0x3E), Fl(8), kLdb, 0}, 2, 0) == 7, "time: early load: LD.B behind XB (float group): 4, then 3");
    Check(run({RR(0x3E), Fl(12), kLdb, 0}, 2, 0) == 14, "time: early load: LD.B behind MPYHW (float group): 11, then 3");
    Check(run({RR(0x3A), 0, kLdb, 0}, 2, 0) == 33, "time: early load: not behind CAXI (26 clocks, but not long): 28, then 5");
    Check(run({RR(0x38), 0, kLdb, 0}, 2, 0) == 10, "time: early load: not behind IN.B, nor as behind a load: 5, then 5");
    // OUT behind OUT, IN.W
    Check(run({RR(0x3C, 7, 6), 0, RR(0x3C, 7, 6), 0}, 2, 0) == 7, "time: OUT.B behind OUT.B: 3, then 4");
    Check(run({RR(0x3F, 7, 6), 0, RR(0x3F, 7, 6), 0}, 2, 0) == 9, "time: OUT.W behind OUT.W: 3, then 6");
    Check(run({RR(0x3B), 0}, 1, 0) == 7, "time: IN.W: 5 and the fetch");
    {
        // the cache's address tag: kAt and kAt + 1 KB use the same line; one must not count as the other
        run({kMov}, 1, 2);
        memcpy(&mem[(kAt & 0xFFFFFF) + 0x400], &kMov, 2);
        c.pc = kAt + 0x400, c.cycles = 0, v810_step(&c);
        Check(c.cycles == 4, "time: cache tag: 1 KB further on, the same line holds another address: it comes in");
        c.pc = kAt, c.cycles = 0, v810_step(&c);
        Check(c.cycles == 4, "time: cache tag: and the first address has to come in again");
        memcpy(&mem[(kAt & 0xFFFFFF) + 8], &kMov, 2);
        c.pc = kAt + 8, c.cycles = 0, v810_step(&c); // the next line: kAt's stays
        c.pc = kAt, c.cycles = 0, v810_step(&c);
        Check(c.cycles == 1, "time: cache tag: the next line doesn't push kAt's out");
    }

    for (const BitResult& t : bit_results)
    {
        start(RR(0x1F, 0, t.sub), 0);
        memcpy(&mem[0x1000], &kSource, 4), memcpy(&mem[0x1100], &kDestination, 4);
        c.r[30] = 0x1000, c.r[29] = 0x1100, c.r[28] = 32, c.r[27] = c.r[26] = 0;
        v810_step(&c);
        Check(word(0x1100) == t.want && word(0x1000) == kSource && c.r[28] == 0 && c.r[30] == 0x1004 && c.r[29] == 0x1104 && c.pc == kAt + 2, t.text);
    }
    for (const SearchResult& t : search_results)
    {
        start(RR(0x1F, 0, t.sub), 0);
        memcpy(&mem[0x1000], &t.word, 4);
        c.r[30] = 0x1000, c.r[29] = 0, c.r[28] = 32, c.r[27] = t.from, c.r[26] = 0;
        v810_step(&c);
        Check(c.r[29] == 4 && c.r[28] == 28 && !c.z && c.r[30] == 0x1000 && c.r[27] == (t.from ? 28u : 3u) && c.pc == kAt + 2, t.text);
    }
}

// ---- 4. recompiled code against the interpreter ----

static uint32_t Crc32(const uint8_t* p, size_t n)
{
    uint32_t v = 0xFFFFFFFF;
    while (n--)
    {
        v ^= *p++;
        for (int k = 0; k < 8; k++)
            v = v >> 1 ^ (v & 1 ? 0xEDB88320 : 0);
    }
    return ~v;
}

struct Side
{
    V810 cpu;
    TestBus bus;
    bool changed; // the program in memory isn't what it was any more
};
static uint64_t g_native = 0, g_steps = 0;

static void RunTurn(Side& s, const TestProgram* p)
{
    V810* c = &s.cpu;
    if (!p)
        return v810_run(c);
    while (c->cycles < c->limit)
    {
        const V810Block* b = nullptr;
        if (c->code_changed)
        {
            c->code_changed = 0;
            s.changed = true;
        }
        if (!v810_irq_ready(c) && !(c->psw & V810_AE) && !c->halted && !c->fatal)
            for (uint32_t k = 0; k < p->block_count && !b; k++)
                if (p->blocks[k].addr == c->pc)
                    b = &p->blocks[k];
        if (b && s.changed && Crc32(s.bus.mem + (b->first & 0xFFFFFF), b->size) != b->crc)
            b = nullptr;
        if (b)
            b->run(c), g_native++;
        else
            v810_step(c), g_steps++;
    }
}

static void PutPrograms(uint8_t* mem)
{
    for (const TestProgram& p : programs)
        memcpy(mem + (p.base & 0xFFFFFF), p.halves, 2 * p.half_count);
    // interrupts and TRAPs come straight back
    for (uint32_t at = 0xFFFE00; at < 0xFFFFC0; at += 16)
        if (at < 0xFFFF00 || at >= 0xFFFFA0)
            mem[at] = 0x00, mem[at + 1] = 0x64; // RETI
}

// Compiled code asks before every instruction: one clock of time means one instruction, and with the address trap on it
// leaves the work to the interpreter, which knows where to stop.
static void TestCompiledStops()
{
    auto a = std::make_unique<Side>(), b = std::make_unique<Side>();
    std::vector<uint8_t> ma(kMemory), mb;
    PutPrograms(ma.data());
    mb = ma;
    a->bus.mem = ma.data(), b->bus.mem = mb.data();
    for (const TestProgram& p : programs)
        for (uint32_t k = 0; k < p.block_count; k++)
        {
            V810 c = {};
            for (uint32_t r = 1; r < 32; r++)
                c.r[r] = 0x05001000 + 0x100 * r; // plain addresses, away from the programs
            c.pc = p.blocks[k].addr, c.limit = 1;
            a->cpu = b->cpu = c;
            a->cpu.user = &a->bus, b->cpu.user = &b->bus;
            v810_step(&a->cpu);
            p.blocks[k].run(&b->cpu);
            Check(b->cpu.pc == a->cpu.pc && b->cpu.cycles == a->cpu.cycles && !memcmp(b->cpu.r, a->cpu.r, sizeof c.r), "compiled code: one instruction");
            b->cpu = c, b->cpu.user = &b->bus, b->cpu.limit = 1000000, b->cpu.psw |= V810_AE;
            p.blocks[k].run(&b->cpu);
            Check(b->cpu.pc == c.pc && !b->cpu.cycles, "compiled code: the address trap is on");
            a->bus.count = b->bus.count = 0;
            PutPrograms(ma.data()), PutPrograms(mb.data());
        }
}

// A program that changes an instruction a little further on, in the same function (make_tests.py's last one).
static void TestOwnChange()
{
    const TestProgram& p = programs[sizeof(programs) / sizeof(programs[0]) - 1];
    for (const TestProgram* code : {(const TestProgram*)nullptr, &p})
    {
        auto s = std::make_unique<Side>();
        std::vector<uint8_t> mem(kMemory);
        PutPrograms(mem.data());
        s->cpu = {};
        s->cpu.user = &s->bus, s->bus.mem = mem.data(), s->bus.count = 0, s->changed = false;
        s->bus.code_first = p.base & 0xFFFFFF, s->bus.code_end = s->bus.code_first + 2 * p.half_count;
        s->cpu.pc = s->cpu.r[1] = p.base, s->cpu.r[2] = 0x40A9; // mov 9, r5
        s->cpu.limit = 20;
        RunTurn(*s, code);
        Check(s->cpu.r[5] == 9, code ? "a changed instruction, compiled" : "a changed instruction, interpreted");
    }
}

static void TestRecompiled()
{
    auto a = std::make_unique<Side>(), b = std::make_unique<Side>(); // a: interpreter only; b: recompiled where there is some
    std::vector<uint8_t> start(kMemory), ma, mb;
    for (size_t k = 0; k < kMemory; k += 4)
    {
        const uint32_t v = Rnd() & 1 ? OddFloat(0x40000000) : Odd32();
        memcpy(&start[k], &v, 4);
    }
    PutPrograms(start.data());
    ma = mb = start;
    a->bus.mem = ma.data(), b->bus.mem = mb.data();
    uint64_t turns = 0, accesses = 0, own_code = 0;
    for (const TestProgram& p : programs)
    {
        for (uint32_t k = 0; k < p.block_count; k++)
            if (Crc32(&start[p.blocks[k].first & 0xFFFFFF], p.blocks[k].size) != p.blocks[k].crc)
                Fail("a block's CRC doesn't match its program");
        for (uint32_t s = 0; s < p.start_count; s++)
            for (int round = 0; round < 40; round++)
            {
                g_rng = ((uint64_t)p.starts[s] << 20) + (uint64_t)round * 977 + 1;
                V810 c = {};
                for (int i = 1; i < 32; i++)
                    c.r[i] = Rnd() % 3 == 0 ? OddFloat(0x3F800000) : Odd32();
                c.r[28] = Rnd() % 300; // lengths of bit strings
                v810_set_psw(&c, (Rnd() & 0xF000F) | (Rnd() % 4 ? 0 : V810_EP) | (Rnd() % 4 ? 0 : V810_ID) | (Rnd() % 16 ? 0 : V810_AE));
                c.pc = p.starts[s];
                c.adtre = p.starts[Rnd() % p.start_count];
                a->cpu = b->cpu = c;
                a->cpu.user = &a->bus, b->cpu.user = &b->bus;
                for (Side* side : {a.get(), b.get()})
                {
                    side->changed = false;
                    side->bus.code_first = p.base & 0xFFFFFF;
                    side->bus.code_end = side->bus.code_first + 2 * p.half_count;
                }
                if (round % 8 == 7) // now and then it writes over itself
                    for (int i = 1; i < 26; i++)
                        a->cpu.r[i] = b->cpu.r[i] = p.base + Rnd() % (2 * p.half_count);
                bool wrote_code = false, differs = false;
                // short turns of random length, sometimes with an interrupt at the start of one
                for (int turn = 0; turn < 24 && !differs; turn++)
                {
                    // a jump or an exception may have led out of the program; nothing to compare there
                    if (a->cpu.pc - p.base >= 2 * p.half_count && a->cpu.pc < 0xFFFFFE00)
                        break;
                    const uint32_t len = 1 + Rnd() % (round & 1 ? 600 : 40), irq = Rnd() % 12 == 0 ? 1 + Rnd() % 16 : 0;
                    for (Side* side : {a.get(), b.get()})
                    {
                        side->bus.count = 0;
                        side->cpu.limit = side->cpu.cycles + len;
                        side->cpu.irq = (uint8_t)irq;
                        RunTurn(*side, side == b.get() ? &p : nullptr);
                    }
                    turns++;
                    accesses += a->bus.count;
                    bool same = a->bus.count == b->bus.count;
                    for (uint32_t i = 0; i < a->bus.count; i++)
                    {
                        const BusAccess &x = a->bus.log[i], &y = b->bus.log[i];
                        same = same && x.at == y.at && x.addr == y.addr && x.data == y.data && x.write == y.write && x.bytes == y.bytes;
                    }
                    wrote_code |= a->cpu.code_changed || b->changed;
                    V810 x = a->cpu, y = b->cpu;
                    x.user = y.user = nullptr;
                    x.code_changed = y.code_changed = 0;
                    if (!same || memcmp(&x, &y, sizeof x))
                    {
                        char t[200];
                        snprintf(t, sizeof t, "program %08X start %08X round %d turn %d: %s; pc %X / %X, cycles %llu / %llu", p.base, p.starts[s],
                                 round, turn, same ? "registers differ" : "bus accesses differ", x.pc, y.pc, (unsigned long long)x.cycles,
                                 (unsigned long long)y.cycles);
                        Fail(t);
                        differs = true;
                    }
                }
                own_code += wrote_code;
                if (wrote_code || differs) // both sides from the same picture again
                {
                    PutPrograms(ma.data());
                    mb = ma;
                }
            }
        if (ma != mb)
        {
            Fail("memory differs after program " + std::to_string(p.base));
            mb = ma;
        }
        PutPrograms(ma.data()); // it may have written over a later one
        PutPrograms(mb.data());
    }
    printf("recompiled against interpreted: %llu turns, %llu bus accesses, %llu entries into recompiled code, %llu single steps "
           "beside it, %llu runs changed their own program\n",
           (unsigned long long)turns, (unsigned long long)accesses, (unsigned long long)g_native, (unsigned long long)g_steps,
           (unsigned long long)own_code);
    if (g_native < 1000 || own_code < 100)
        Fail("recompiled code, or code that changes itself, hardly ran");
}

int RunVbTests(bool print); // tools/vb_test: the Virtual Boy around the processor

int main(int argc, char** argv)
{
    if (argc > 1 && !strcmp(argv[1], "--vb-print"))
        return RunVbTests(true) ? 1 : 0;
    TestWholeNumbers();
    TestFloats();
    TestBitStrings();
    TestExceptions();
    TestResults();
    TestCompiledStops();
    TestOwnChange();
    TestRecompiled();
    g_failed += RunVbTests(false);
    printf(g_failed ? "%d FAILED\n" : "all V810 and Virtual Boy tests passed\n", g_failed);
    return g_failed ? 1 : 0;
}
