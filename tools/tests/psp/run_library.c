/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Runs the test module (programs.c) from the library tables tools/psp/recompile.py writes, with the header the player's PC
 * uses (runtime/psp/psp_cpu.h) and a made-up console behind PspCalls.
 *
 *   run_library IMAGE ADDRESS ENTRY DISTANCE [SLICE]     (hex; DISTANCE from where it was built for; SLICE: cycles, 100)
 * After the module's numbers: what the memory's borders did (a word at the end of RAM, video memory, nothing, an odd address). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "psp/psp_cpu.h"
#undef MIPS_CODE_STOP
#define MIPS_CODE_STOP(s) ((void)((s)->floor = PSP_NEVER))
#define RAM 0x08000000u
#define RAM_SIZE 0x02000000u
#define MIPS_CODE_PTR(s, a, len) ((s)->mem + (a))
#define MIPS_CODE_LINE(a) (((a) - RAM & (RAM_SIZE - 1)) >> 4)
#define MIPS_CODE_LINES (RAM_SIZE >> 4)
#include "mips/mips_code.h"

#define EXIT 0x08000040u
const PspLibrary* psp_game_code(uint32_t abi);
static unsigned calls, bad, stops;
static const PspModuleCode* code;

static void import(MipsState* s, uint32_t stub)
{
    const MipsImport* i = code->piece->imports;
    const uint32_t built = stub - s->code_move[0];
    if (s->down + 2 < s->floor) { s->down += 2; s->pc = stub; return; }
    while (i->library && i->addr != built) i++;
    if (!i->library || strcmp(i->library, "TestSystem")) { printf("no import at %08x\n", stub); exit(3); }
    calls++;
    switch (i->number)
    {
    case 0x11110001: printf("%08x\n", s->r[4]); break;
    case 0x11110002: s->pc = EXIT; break;
    case 0x11110003: s->f[0] = fp_mul(s->f[12], 0x3F000000u, 0); break;
    default: printf("asked for %08x\n", i->number); exit(3);
    }
}
static void raise_(MipsState* s, uint32_t c, uint32_t pc, uint32_t slot) { (void)s; printf("raised %u at %08x %u\n", c, pc, slot); exit(3); }
static void interpret(MipsState* s, uint32_t word) { (void)s; printf("nothing can interpret %08x here\n", word); exit(3); }
static void bad_access(MipsState* s, uint32_t a, uint32_t size, uint32_t store, uint32_t pc) { (void)s; bad++; printf("bad %08x %u %u at %08x\n", a, size, store, pc); }
static void changed(MipsState* s, uint32_t a, uint32_t n) { (void)s; (void)a; (void)n; }
#undef vfpu_dot
#undef vrnd_init
#undef vrnd_generate
#undef vfpu_sin
#undef vfpu_cos
#undef vfpu_asin
#undef vfpu_rcp
#undef vfpu_sqrt
#undef vfpu_rsqrt
#undef vfpu_exp2
#undef vfpu_rexp2
#undef vfpu_log2
#undef vfpu_h2f
#undef vfpu_f2h
static const PspCalls CALLS = { import, raise_, interpret, bad_access, changed, vfpu_dot,
    { vfpu_sin, vfpu_cos, vfpu_asin, vfpu_rcp, vfpu_sqrt, vfpu_rsqrt, vfpu_exp2, vfpu_rexp2, vfpu_log2, vfpu_h2f, vfpu_f2h, 0 }, vrnd_init, vrnd_generate };

int main(int argc, char** argv)
{
    static MipsState s;
    /* (from console address 04000000 to the end of RAM; mem is where address 0 would be) */
    uint8_t* memory = (uint8_t*)calloc(1, RAM + RAM_SIZE - 0x04000000u + 16);
    const PspLibrary* library = psp_game_code(PSP_LIBRARY_ABI);
    uint32_t slice = argc > 5 ? (uint32_t)strtoul(argv[5], NULL, 16) : 100;
    long long ran = 0;
    FILE* f;
    if (argc < 5 || !memory || !library || library->count != 1 || psp_game_code(PSP_LIBRARY_ABI + 1) || !(f = fopen(argv[1], "rb"))) return 2;
    code = library->modules;
    s.mem = (uint8_t*)((uintptr_t)memory - 0x04000000u);
    s.calls = &CALLS;
    s.ram_end = RAM + RAM_SIZE;
    if (!fread(memory + (strtoul(argv[2], NULL, 16) - 0x04000000u), 1, 0x100000, f)) return 2;
    fclose(f);
    if (!mips_code_init(&s) || !mips_code_add_at(&s, code->piece, (uint32_t)strtoul(argv[4], NULL, 16))) return 2;
    s.pc = (uint32_t)strtoul(argv[3], NULL, 16);
    s.ctrl[0] = s.ctrl[1] = 0xE4;
    s.r[29] = RAM + RAM_SIZE - 64;
    while (s.pc != EXIT && ran < 100000000)
    {
        MipsFn fn;
        const MipsImport* i = code->piece->imports;
        while (i->library && i->addr + s.code_move[0] != s.pc) i++;
        s.floor = 0;
        s.down = (int32_t)slice;
        if (i->library) { const uint32_t stub = s.pc; s.pc = s.r[31]; s.down -= 2; import(&s, stub); }   /* (the time was over at a stub) */
        else
        {
            if (!(fn = mips_code_find(&s, s.pc))) { printf("no code for %08x\n", s.pc); return 1; }
            fn(&s);
        }
        ran += (int32_t)slice - s.down;
        stops++;
    }
    printf("ran %lld cycles, %u system calls\n", ran, calls);
    psp_st32(&s, 0x09FFFFFCu, 0x11223344u, 1);
    printf("%08x %02x ", psp_ld32(&s, 0x09FFFFFCu, 1), psp_ld8(&s, 0x09FFFFFFu, 1));
    psp_st16(&s, 0x04000002u, 0xABCDu, 1);
    printf("%08x\n", psp_ld32(&s, 0x04000000u, 1));
    psp_ld32(&s, 0x0A000000u, 0x10); psp_ld16(&s, 0x08800001u, 0x14); psp_st32(&s, 0u, 1, 0x18); psp_ld8(&s, 0x84000000u, 0x1C);
    mips_code_free(&s);
    free(memory);
    return s.pc != EXIT || bad != 4;
}
