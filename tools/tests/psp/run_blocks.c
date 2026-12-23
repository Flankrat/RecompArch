/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Plays a random program (psp_blocks.py) from many starts, each until it returns, and prints a checksum
 * of everything it left behind and the time it took.
 *
 *   run_blocks IMAGE SEED START...        (IMAGE: 1 MB of memory; starts: addresses in hex)
 *
 * With WITH_BASE (the toolbox's psp/allegrex_lockstep) PPSSPP's interpreter runs the same program next
 * to it, one instruction after the other, and everything is compared at every stop. */
#include <stdio.h>
#include <stdlib.h>

#include "psp_bus.h"
#include "mips/mips_code.h"

#define EXIT (RAM_BASE + 0x40)
#define DATA (RAM_BASE + 0x80000)
#define STACK (RAM_BASE + 0xF0000)

extern const MipsPiece mips_piece_main;

static uint64_t seed;
static uint32_t rnd(void)
{
    seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17;
    return (uint32_t)(seed >> 16);
}
/* (integers end up in float registers too, so NaNs and denormals come up all the time) */
static uint32_t rnd_float(void)
{
    const float f = (float)((int)(rnd() % 2001) - 1000) * 0.125f;
    return fp_bits(f == 0.0f ? 1.5f : f);
}
#ifdef WITH_BASE
static int is_nan(uint32_t u) { return (u & 0x7FFFFFFFu) > 0x7F800000u; }
void base_begin(const MipsState* s, uint8_t* ram);
int base_step(void);                       /* one instruction; its cycles, or -1 */
int base_run(int cycles);                  /* its own loop until the time is over; the cycles it took */
void base_state(MipsState* s, int* slot);  /* its registers */
void base_set(const MipsState* s);
#else
void test_interpret(MipsState* s, uint32_t word) { (void)s; printf("nothing can interpret %08x here\n", word); exit(3); }
#endif

static void begin(MipsState* s, uint32_t start)
{
    int i;
    memset(s->r, 0, sizeof s->r);
    for (i = 1; i < 32; i++)
        switch (rnd() % 5)
        {
        case 0: s->r[i] = rnd() % 64; break;
        case 1: { static const uint32_t edge[] = { 0, 1, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF, 0xFFFF8000 }; s->r[i] = edge[rnd() % 6]; break; }
        case 2: s->r[i] = rnd_float(); break;
        default: s->r[i] = rnd();
        }
    s->r[16] = DATA + 0x400 + (rnd() % 16) * 64;
    s->r[17] = DATA + 0x400 + (rnd() % 16) * 64;
    s->r[29] = STACK;
    s->r[31] = EXIT;
    s->hi = rnd(); s->lo = rnd();
    for (i = 0; i < 128; i++) s->v[i] = rnd_float();
    for (i = 0; i < 32; i++) s->f[i] = rnd_float();
    memset(s->ctrl, 0, sizeof s->ctrl);
    s->ctrl[0] = s->ctrl[1] = 0xE4;
    s->ctrl[3] = rnd() & 0x3F;
    s->ctrl[7] = 0x7772CEAB;
    for (i = 8; i < 16; i++) s->ctrl[i] = 0x3F800000u | (rnd() & 0xFFFFF);
    s->fcr31 = 0; s->fcond = rnd() & 1; s->ll = 0;
    s->pc = start; s->pend_reg = s->interp_next = s->stopped = 0;
    s->cycles = 0;
    for (i = 0; i < 0x1000; i += 4) test_store(s, DATA + i, rnd() & 1 ? rnd_float() : rnd(), 4);
}

static uint64_t mix(uint64_t h, uint32_t v) { h = (h ^ v) * 0x100000001B3ull; return h ^ h >> 29; }
static uint64_t checksum(const MipsState* s)
{
    uint64_t h = 0xCBF29CE484222325ull;
    int i;
    for (i = 0; i < 32; i++) h = mix(h, s->r[i]);
    h = mix(mix(h, s->hi), s->lo);
    for (i = 0; i < 128; i++) h = mix(h, s->v[i]);
    for (i = 0; i < 16; i++) h = mix(h, s->ctrl[i]);
    for (i = 0; i < 32; i++) h = mix(h, s->f[i]);
    h = mix(mix(mix(h, s->fcr31), s->fcond), s->ll);
    h = mix(h, (uint32_t)s->cycles);
    for (i = 0; i < 0x1000; i += 4) { uint32_t v; memcpy(&v, s->ram + RAM_AT(DATA) + i, 4); h = mix(h, v); }
    return h;
}

#ifdef WITH_BASE
static int compare(MipsState* a, uint8_t* base_ram, uint32_t start, uint32_t from, long long base_cycles)
{
    static MipsState b;
    int i, slot, bad = 0;
    base_state(&b, &slot);
#define CHECK(name, i, x, y, floats) \
    if ((x) != (y)) \
    { \
        if (floats && is_nan((uint32_t)(x)) && is_nan((uint32_t)(y))) (x) = (y); /* (which NaN is the PC's choice) */ \
        else { printf("  %s%d: ours %08llx, PPSSPP %08llx\n", name, i, (unsigned long long)(x), (unsigned long long)(y)); bad = 1; } \
    }
    for (i = 0; i < 32; i++) CHECK("r", i, a->r[i], b.r[i], 1)
    for (i = 0; i < 128; i++) CHECK("v", i, a->v[i], b.v[i], 1)
    for (i = 0; i < 16; i++) CHECK("ctrl", i, a->ctrl[i], b.ctrl[i], 1)
    for (i = 0; i < 32; i++) CHECK("f", i, a->f[i], b.f[i], 1)
    CHECK("hi", 0, a->hi, b.hi, 0) CHECK("lo", 0, a->lo, b.lo, 0) CHECK("fcond", 0, a->fcond, b.fcond, 0) CHECK("ll", 0, a->ll, b.ll, 0)
    CHECK("fcr31", 0, a->fcr31, b.fcr31, 0) CHECK("pc", 0, a->pc, b.pc, 0) CHECK("cycles", 0, a->cycles, base_cycles, 0)
    if (slot) { printf("  PPSSPP is in a delay slot\n"); bad = 1; }
    for (i = 0; i < 0x1000; i += 4)
    {
        uint32_t x, y;
        memcpy(&x, a->ram + RAM_AT(DATA) + i, 4); memcpy(&y, base_ram + RAM_AT(DATA) + i, 4);
        if (x != y && is_nan(x) && is_nan(y)) memcpy(a->ram + RAM_AT(DATA) + i, &y, 4);
        else CHECK("memory ", i, x, y, 0)
    }
    if (bad) printf("differs: start %08x, the block(s) from %08x\n", start, from);
    return bad;
}
#endif

int main(int argc, char** argv)
{
    static MipsState s;
    static uint8_t image[RAM_SIZE];
    FILE* f;
    int n;
    unsigned long long stops = 0, ran = 0, interpreted = 0, slices = 0, sooner = 0, later = 0;
    if (argc < 4 || !(f = fopen(argv[1], "rb"))) return 2;
    if (fread(image, 1, RAM_SIZE, f) != RAM_SIZE) return 2;
    fclose(f);
    s.ram = (uint8_t*)malloc(RAM_SIZE);
    /* the last bytes of the memory: what goes past them is at its start again */
    test_store(&s, RAM_BASE + RAM_SIZE - 1, 0x11223344, 4);
    if (s.ram[RAM_SIZE - 1] != 0x44 || s.ram[0] != 0x33 || s.ram[2] != 0x11 || test_load(&s, RAM_BASE + RAM_SIZE - 1, 4) != 0x11223344) return 2;
    if (!mips_code_init(&s) || !mips_code_add(&s, &mips_piece_main)) return 2;
    for (n = 3; n < argc; n++)
    {
        const uint32_t start = (uint32_t)strtoul(argv[n], NULL, 16);
        uint64_t sum;
#ifdef WITH_BASE
        static uint8_t* base_ram;
        long long base_cycles = 0;
#endif
        memcpy(s.ram, image, RAM_SIZE);
        memset(s.code->ok, 0, s.code->funcs);
        seed = (strtoull(argv[2], NULL, 0) * 1000 + (unsigned)n) * 0x9E3779B97F4A7C15ull | 1;
        begin(&s, start);
#ifdef WITH_BASE
        if (!base_ram) base_ram = (uint8_t*)calloc(1, 0x2000000);
        memcpy(base_ram, s.ram, RAM_SIZE);
        base_begin(&s, base_ram);
#endif
        while (s.pc != EXIT && !s.stopped && s.cycles < 10000000)
        {
            const uint32_t from = s.pc;
            MipsFn fn = NULL;
            s.limit = s.cycles + 1 + rnd() % 40;
            if (!MIPS_MUST_INTERPRET(&s)) fn = mips_code_find(&s, s.pc);
            if (fn)
            {
#ifdef WITH_BASE
                /* the clock is looked at in the same places, but for the few where PPSSPP looks once more */
                const long long left = s.limit - s.cycles, before = s.cycles;
                fn(&s);
                /* (it also leaves for a function that wasn't looked at yet: then its time wasn't over) */
                if (!MIPS_MUST_INTERPRET(&s))   /* (nor when it leaves because a prefix waits) */
                {
                    base_cycles += base_run((int)(s.cycles - before < left ? s.cycles - before : left));
                    slices++;
                    if (base_cycles < s.cycles) sooner++;
                }
                if (base_cycles > s.cycles) { later++; printf("PPSSPP went on past our stop at %08x\n", s.pc); return 1; }
#else
                fn(&s);
#endif
            }
            else
            {
#ifdef WITH_BASE
                /* PPSSPP's interpreter takes over until the prefix is used */
                int slot;
                do
                {
                    base_cycles += base_step();
                    interpreted++;
                    base_state(&s, &slot);
                } while (slot);
                s.cycles = base_cycles;
                memcpy(s.ram, base_ram, RAM_SIZE);
#else
                printf("no code for %08x\n", s.pc);
                return 1;
#endif
            }
            stops++;
#ifdef WITH_BASE
            while (base_cycles < s.cycles)
            {
                const int c = base_step();
                if (c < 0) { printf("PPSSPP doesn't know the instruction\n"); return 1; }
                base_cycles += c;
            }
            { MipsState b; int slot; for (base_state(&b, &slot); slot; base_state(&b, &slot)) base_cycles += base_step(); }
            if (compare(&s, base_ram, start, from, base_cycles)) return 1;
#else
            (void)from;
#endif
        }
        if (s.pc != EXIT) { printf("never came back from %08x\n", start); return 1; }
        ran += (unsigned long long)s.cycles;
        sum = checksum(&s);
        printf("%08x %016llx\n", start, (unsigned long long)sum);
    }
    printf("stops %llu cycles %llu interpreted %llu slices %llu sooner %llu\n", stops, ran, interpreted, slices, sooner);
    (void)later;
    return 0;
}
