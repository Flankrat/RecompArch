/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Runs a small Nintendo 64 program for the tests (tools/tests/test_n64_mips.py): with the interpreter alone, or
 * with the compiled code and the interpreter where there is none, and prints the state at the end.
 *
 *   runner interp|compiled GAME.z64 ENTRY SLICE LIMIT [ADDRESS]
 *     GAME: big-endian. ENTRY: hex start address. SLICE: cycles per time slice. LIMIT: cycles in all.
 *     ADDRESS: also print the 16 words there.
 *   runner cases interp|compiled < cases       one instruction per case (test_n64_mips.py writes them)
 *
 * The console around the processor is only what the tests need: 4 MiB of memory, the cartridge at B0000000 (read
 * only), a word at BFFFFFF0 that ends the program, and addresses below 80000000 that miss in the TLB. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vr4300_interp.h"
#include "code_table.h"

#define RAM (4u << 20)
#ifdef HAVE_CODE
extern const N64GameCode n64_game_code;
#else
static const N64GameCode n64_game_code = { sizeof(N64Cpu), 0, 0, NULL };
#endif
static uint8_t ram[RAM], lines[RAM >> 5], live_functions[16384], *cart;
static uint32_t live_pieces[4096];
static N64Live live = { live_functions, live_pieces, 0 };
static uint32_t cart_size;
static int done, refresh = 1, only_ram;   /* only_ram: anything but memory is an address error (cases) */
static uint64_t cop0[32];

static int bus_load(N64Cpu* s, uint64_t va, int size, uint64_t* out)
{
    uint32_t pa = (uint32_t)va & 0x1FFFFFFF, off = pa - 0x10000000;
    if (only_ram) return n64_fault_addr(s, N64_EXC_ADDR_LOAD, va);
    if ((va >> 30) != 0x3FFFFFFFEull) { n64_fault_addr(s, N64_EXC_TLB_LOAD, va); s->exc_refill = 1; return 1; }
    *out = 0;
    if (off < cart_size && (uint32_t)size <= cart_size - off)
        for (int i = 0; i < size; i++) *out = *out << 8 | cart[off + (uint32_t)i];
    return 0;
}
static int bus_store(N64Cpu* s, uint64_t va, int size, uint64_t v)
{
    (void)size; (void)v;
    if (only_ram) return n64_fault_addr(s, N64_EXC_ADDR_STORE, va);
    if ((va >> 30) != 0x3FFFFFFFEull) { n64_fault_addr(s, N64_EXC_TLB_STORE, va); s->exc_refill = 1; return 1; }
    if ((uint32_t)va == 0xBFFFFFF0u) { done = 1; s->stop = 1; }
    return 0;
}
static uint64_t bus_cop0_read(N64Cpu* s, int reg) { (void)s; return cop0[reg]; }
static void bus_cop0_write(N64Cpu* s, int reg, uint64_t v) { (void)s; cop0[reg] = v; }
static void bus_tlb(N64Cpu* s, uint32_t w) { (void)s; (void)w; }
static int bus_cache(N64Cpu* s, int op, uint64_t va) { (void)s; (void)va; if (!(op & 3)) refresh = 1; return 0; }
static const N64Bus bus = { bus_load, bus_store, bus_cop0_read, bus_cop0_write, bus_tlb, bus_cache };

static void print_state(const N64Cpu* s, uint32_t ram_bytes)
{
    int ex = s->status >> 1 & 1;
#define U(v) ((unsigned long long)(v))
    printf("%llx %x %x %x %llx %llx %llx %llx", U(s->pc),
           ex ? (s->cause >> 2 & 31) | (s->cause >> 28 & 3) << 8 | (s->cause >> 31) << 16 | 1u << 20 : 0, s->fcr31, s->llbit,
           U(s->epc), U(s->bad_vaddr), U(s->hi), U(s->lo));
    for (int i = 0; i < 32; i++) printf(" %llx", U(s->r[i]));
    for (int i = 0; i < 32; i++) printf(" %llx", U(s->f[i]));
    printf(" %llx", U(n64_hash(ram, ram_bytes)));
}

/* Runs until `limit` cycles are used or the program ends; returns the cycles used and counts who did them. */
static int64_t run(N64Cpu* s, int compiled, int64_t slice, int64_t limit, int64_t by[2])
{
    int64_t used = 0;
    done = 0;
    while (!done && used < limit)
    {
        s->budget = slice;
        while (!done && s->budget > 0)
        {
            int64_t before = s->budget;
            N64CompiledFn fn = NULL;
            s->stop = 0;
            if (compiled)
            {
                if (refresh || s->code_written) { n64_refresh(s, &n64_game_code, &live); refresh = 0; }
                fn = n64_find(&n64_game_code, &live, (uint32_t)s->pc);
            }
            if (fn) fn(s);
            if (!fn || s->need_interp)
            {
                s->need_interp = 0;
                by[1] += before - s->budget;   /* (nothing yet: a function that gives up charges nothing) */
                before = s->budget;
                if (n64_interpret_one(s)) { fprintf(stderr, "branch in a delay slot at %llx\n", U(s->pc)); exit(3); }
                by[0] += before - s->budget;
            }
            else by[1] += before - s->budget;
        }
        used += slice - s->budget;
    }
    return used;
}

static int program(int argc, char** argv)
{
    static N64Cpu s;
    int64_t by[2] = { 0, 0 };
    FILE* f = argc == 6 || argc == 7 ? fopen(argv[2], "rb") : NULL;
    if (!f) { fprintf(stderr, "usage: runner interp|compiled GAME ENTRY SLICE LIMIT [ADDRESS]\n"); return 2; }
    fseek(f, 0, SEEK_END);
    cart_size = (uint32_t)ftell(f);
    rewind(f);
    cart = malloc(cart_size);
    if (!cart || fread(cart, 1, cart_size, f) != cart_size) return 2;
    fclose(f);
    if (n64_game_code.piece_count > 4096 || n64_game_code.function_count > sizeof live_functions) return 2;
    if (n64_game_code.abi != sizeof(N64Cpu)) { fprintf(stderr, "code for another N64Cpu\n"); return 2; }
    s.ram = ram; s.ram_size = RAM; s.code_lines = lines; s.bus = &bus;
    s.status = N64_ST_CU1 | N64_ST_FR;
    s.pc = N64_SX32(strtoul(argv[3], NULL, 16));
    s.r[29] = N64_SX32(0x803FFFF0u);
    uint32_t to = (uint32_t)s.pc & 0x1FFFFFFF, size = cart_size - 0x1000;
    if (size > 0x100000) size = 0x100000;
    memcpy(ram + to, cart + 0x1000, size);
    int64_t used = run(&s, !strcmp(argv[1], "compiled"), atoll(argv[4]), atoll(argv[5]), by);
    print_state(&s, RAM);
    printf("\ncycles %lld interpreted %lld compiled %lld ended %d\n", (long long)used, (long long)by[0], (long long)by[1], done);
    if (argc == 7)
        for (uint32_t i = 0, at = (uint32_t)strtoul(argv[6], NULL, 16) & (RAM - 4); i < 16 && at + 4 * i < RAM; i++)
            printf("%08llx%c", U(n64_get(ram + at + 4 * i, 4)), i == 15 ? '\n' : ' ');
    return 0;
}

static int cases(int compiled)
{
    static N64Cpu s;
    unsigned long long v, st, fc, pc;
    int n = 0;
    only_ram = 1;
    while (scanf("%llx %llx %llx", &st, &fc, &pc) == 3)
    {
        int m;
        memset(&s, 0, sizeof s);
        memset(ram, 0, 65536);
        s.ram = ram; s.ram_size = 65536; s.code_lines = lines; s.bus = &bus;
        s.status = (uint32_t)st; s.fcr31 = (uint32_t)fc; s.pc = N64_SX32(pc);
        if (scanf("%llx", &v) != 1) return 2;
        s.hi = v;
        if (scanf("%llx", &v) != 1) return 2;
        s.lo = v;
        for (int i = 0; i < 32; i++) { if (scanf("%llx", &v) != 1) return 2; s.r[i] = v; }
        for (int i = 0; i < 32; i++) { if (scanf("%llx", &v) != 1) return 2; s.f[i] = v; }
        if (scanf("%d", &m) != 1) return 2;
        while (m--)
        {
            unsigned a, w;
            if (scanf("%x %x", &a, &w) != 2) return 2;
            for (int i = 0; i < 4; i++) ram[(a & 0xFFFC) + (unsigned)i] = (uint8_t)(w >> (24 - 8 * i));
        }
        if (compiled)
        {
            /* the case's code is piece number n; only one unit is run */
            const N64Piece* p = &n64_game_code.pieces[n];
            s.budget = 1;
            s.pc = N64_SX32(pc);
            if (p->start != (uint32_t)pc || p->entries[0].pc != (uint32_t)pc) { fprintf(stderr, "case %d: wrong piece\n", n); return 2; }
            p->entries[0].fn(&s);
            if (s.need_interp) n64_interpret_one(&s);
        }
        else n64_interpret_one(&s);
        print_state(&s, 65536);
        printf("\n");
        n++;
    }
    return 0;
}

int main(int argc, char** argv)
{
    if (argc == 3 && !strcmp(argv[1], "cases")) return cases(!strcmp(argv[2], "compiled"));
    return program(argc, argv);
}
