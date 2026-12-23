/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Plays the same random programs twice, once with the compiled code and once with the interpreter
 * only, stopping both at the same console time again and again, and compares everything.
 *
 *   lockstep IMAGE STARTS SEED ROUNDS      (image: 2 MB; starts: 32-bit addresses to begin at)
 *
 * Stores into code are held back until both sides have stopped, so what a store does to the rest of its own
 * block isn't compared.
 *
 * MOVED: how far the program lies from the address its compiled code was made for. */
#include <stdio.h>
#include <stdlib.h>

#include "mips_bus.h"
#include "r3000a_interp.h"
#include "mips_run.h"

extern const MipsPiece mips_piece_main, mips_piece_handler;
#ifndef MOVED
#define MOVED 0u
#endif

/* the held stores reach memory; the compiled side is told, as a console's bus would */
static unsigned let_stores_through(MipsState* s, int compiled)
{
    TestConsole* c = con(s);
    unsigned n, i;
    const unsigned count = c->held_count;
    for (n = 0; n < count; n++)
    {
        const uint32_t a = RAM_AT(c->held[n].addr);
        for (i = 0; i < c->held[n].size; i++) c->ram[a + i] = (uint8_t)(c->held[n].value >> 8 * i);
        if (compiled) MIPS_CODE_WRITTEN(s, 0x80000000u | a);
    }
    c->held_count = 0;
    return count;
}

/* memory for one console, with something behind it that only this console has: a read past the end then
 * makes the two differ on every computer, not only where the allocator happens to leave different bytes there */
static uint8_t* new_ram(int behind)
{
    uint8_t* p = (uint8_t*)malloc(RAM_SIZE + 16);
    if (!p) exit(2);
    memset(p + RAM_SIZE, behind, 16);
    return p;
}

static uint64_t seed;
static uint32_t rnd(void)
{
    seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17;
    return (uint32_t)(seed >> 16);
}

static uint8_t* load(const char* path, size_t* size)
{
    FILE* f = fopen(path, "rb");
    uint8_t* p;
    long n;
    if (!f) { printf("can't open %s\n", path); exit(2); }
    fseek(f, 0, SEEK_END); n = ftell(f); rewind(f);
    p = (uint8_t*)malloc((size_t)n + 1);
    if (fread(p, 1, (size_t)n, f) != (size_t)n) exit(2);
    fclose(f);
    *size = (size_t)n;
    return p;
}

/* the registers as the program sees them once a load on its way has landed */
static void landed(const MipsState* s, uint32_t r[32])
{
    memcpy(r, s->r, 32 * sizeof r[0]);
    if (s->pend_reg) r[s->pend_reg] = s->pend_val;
}

static int differ(MipsState* a, MipsState* b, uint32_t start, unsigned round)
{
    uint32_t ra[32], rb[32];
    int i, bad = 0;
    landed(a, ra); landed(b, rb);
#define CHECK(name, x, y) \
    if ((uint64_t)(x) != (uint64_t)(y)) \
    { \
        printf("  %s: compiled %llx, interpreter %llx\n", name, (unsigned long long)(x), (unsigned long long)(y)); \
        bad = 1; \
    }
    for (i = 0; i < 32; i++) { char n[16]; snprintf(n, sizeof n, "r%d", i); CHECK(n, ra[i], rb[i]); }
    for (i = 0; i < 32; i++) { char n[20]; snprintf(n, sizeof n, "cop0r%d", i); CHECK(n, a->cop0[i], b->cop0[i]); }
    CHECK("hi", a->hi, b->hi) CHECK("lo", a->lo, b->lo) CHECK("pc", a->pc, b->pc) CHECK("slot", a->slot, b->slot)
    CHECK("cycles", a->cycles, b->cycles) CHECK("trace", con(a)->trace, con(b)->trace)
    for (i = 0; i < 32; i++) { CHECK("cop2", con(a)->cop2[i], con(b)->cop2[i]) CHECK("ctrl2", con(a)->ctrl2[i], con(b)->ctrl2[i]) }
    if (a->r[0]) { printf("  r0 was written\n"); bad = 1; }
    if (bad) printf("differs: start %08x, round %u, pc %08x, at cycle %lld\n", start, round, b->pc, (long long)b->cycles);
    return bad;
}

int main(int argc, char** argv)
{
    size_t image_size, starts_size;
    uint8_t *image, *starts;
    TestConsole ca, cb;
    static MipsState a, b;
    struct MipsCode *code_a, *code_b;
    unsigned round, rounds, slices = 0, patched = 0;
    uint64_t ran = 0, interpreted = 0;
    if (argc != 5) return 2;
    image = load(argv[1], &image_size);
    starts = load(argv[2], &starts_size);
    if (image_size != RAM_SIZE) return 2;
    seed = strtoull(argv[3], NULL, 0) * 0x9E3779B97F4A7C15ull | 1;
    rounds = (unsigned)atoi(argv[4]);
    memset(&ca, 0, sizeof ca);
    ca.ram = new_ram(0x4A);   /* (4A......: a coprocessor 2 command, which shows in the results) */
    cb = ca;
    cb.ram = new_ram(0x11);
    if (!mips_code_init(&a) || !mips_code_init(&b) || !mips_code_add(&a, &mips_piece_handler) || !mips_code_add_at(&a, &mips_piece_main, MOVED)) return 2;
    code_a = a.code; code_b = b.code;

    for (round = 0; round < rounds; round++)
    {
        const uint32_t at = rnd() % (uint32_t)(starts_size / 4) * 4;
        const uint32_t start = (uint32_t)starts[at] | (uint32_t)starts[at + 1] << 8 | (uint32_t)starts[at + 2] << 16 | (uint32_t)starts[at + 3] << 24;
        int i, k;
        memcpy(ca.ram, image, RAM_SIZE);
        memcpy(cb.ram, image, RAM_SIZE);
        memset(code_a->ok, 0, code_a->funcs); /* (memory was put back behind the code map's back) */
        memset(&a, 0, sizeof a);
        for (i = 1; i < 32; i++)
            switch (rnd() % 6) /* addresses of the data area, small numbers, edges, anything */
            {
            case 0: case 1: case 2: a.r[i] = 0x80100000u + (rnd() & 0xFFFF0) + (rnd() % 8 ? 0 : rnd() & 3); break;
            case 3: a.r[i] = rnd() % 64; break;
            case 4: { static const uint32_t edge[] = { 0, 1, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF, 0xFFFF8000 }; a.r[i] = edge[rnd() % 6]; break; }
            default: a.r[i] = rnd();
            }
        a.r[31] = start; /* a return starts it again */
        a.hi = rnd(); a.lo = rnd();
        a.pc = start; a.npc = start + 4;
        a.cop0[MIPS_C0_STATUS] = (rnd() % 4 ? 0x40000000u : 0) | (rnd() % 8 ? 0x10000000u : 0) | (rnd() % 4 ? 0x401u : 0x701u);
        for (i = 0; i < 32; i++) { ca.cop2[i] = cb.cop2[i] = rnd(); ca.ctrl2[i] = cb.ctrl2[i] = rnd(); }
        ca.trace = cb.trace = 0;
        ca.held_count = cb.held_count = 0;
        b = a;
        a.user = &ca; a.code = code_a; a.code_ok = code_a->ok; a.code_move = code_a->move;
        b.user = &cb; b.code = code_b;
        for (k = 0; k < 40; k++)
        {
            const int64_t t = a.cycles;
            mips_run(&a, a.cycles + 1 + rnd() % 60);
            mips_run(&b, a.cycles);
            ran += (uint64_t)(a.cycles - t);
            slices++;
            if (differ(&a, &b, start, round)) return 1;
            patched += let_stores_through(&a, 1);
            let_stores_through(&b, 0);
            if (!a.pend_reg && !b.pend_reg && !a.slot && !b.slot && rnd() % 4 == 0)
            {
                a.cop0[MIPS_C0_CAUSE] ^= 0x400; /* an interrupt line goes up or down */
                b.cop0[MIPS_C0_CAUSE] ^= 0x400;
            }
        }
        interpreted += a.interpreted;
        if (memcmp(ca.ram, cb.ram, RAM_SIZE)) { printf("memory differs: start %08x, round %u\n", start, round); return 1; }
    }
    printf("ok: %u stops compared, %llu instructions, %llu of them interpreted, %u stores into code\n", slices, (unsigned long long)ran,
           (unsigned long long)interpreted, patched);
    return 0;
}
