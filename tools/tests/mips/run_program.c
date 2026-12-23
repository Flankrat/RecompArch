/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Runs one test program to its `break` and prints the numbers it left at 0x801F0000, then how much of it
 * the interpreter ran and at which addresses.
 *
 *   run_program ENTRY ADDRESS=FILE...       (numbers in hex) */
#include <stdio.h>
#include <stdlib.h>

#include "mips_bus.h"

static uint8_t noted[RAM_SIZE / 4];
#define MIPS_NOTE_INTERPRETED(s, pc) (noted[RAM_AT(pc) / 4] = 1)

#include "r3000a_interp.h"
#include "mips_run.h"

void test_code_written(MipsState* s, uint32_t a) { MIPS_CODE_WRITTEN(s, a); }

#ifndef PIECES
#define PIECES X(main)
#endif
#define X(name) extern const MipsPiece mips_piece_##name;
PIECES
#undef X

int main(int argc, char** argv)
{
    static MipsState s;
    static TestConsole c;
    uint32_t i, n;
    if (argc < 3) return 2;
    c.ram = (uint8_t*)calloc(1, RAM_SIZE);
    s.user = &c;
    if (!mips_code_init(&s)) return 2;
#define X(name) if (!mips_code_add(&s, &mips_piece_##name)) return 2;
    PIECES
#undef X
    for (i = 2; i < (uint32_t)argc; i++)
    {
        char* end;
        const uint32_t at = RAM_AT((uint32_t)strtoul(argv[i], &end, 16));
        FILE* f = fopen(end + 1, "rb");
        if (!f || !fread(c.ram + at, 1, RAM_SIZE - at, f)) { printf("can't read %s\n", end + 1); return 2; }
        fclose(f);
    }
    s.pc = (uint32_t)strtoul(argv[1], NULL, 16);
    s.npc = s.pc + 4;
    s.r[29] = 0x801E0000u;
    while (s.pc != 0x80000080u && s.cycles < 200000000) mips_run(&s, s.cycles + 1);
    if ((s.cop0[MIPS_C0_CAUSE] >> 2 & 31) != MIPS_EXC_BP)
    {
        printf("stopped by exception %u at %08x, not by its break\n", (unsigned)(s.cop0[MIPS_C0_CAUSE] >> 2 & 31), s.cop0[MIPS_C0_EPC]);
        return 1;
    }
    n = test_ld32(&s, 0x801F0000u);
    for (i = 0; i <= n; i++) printf("%08x\n", test_ld32(&s, 0x801F0000u + 4 * i));
    printf("ran %lld interpreted %llu\n", (long long)s.cycles, (unsigned long long)s.interpreted);
    for (i = 0; i < RAM_SIZE / 4; i++) if (noted[i]) printf("at %08x\n", 0x80000000u + 4 * i);
    return 0;
}
