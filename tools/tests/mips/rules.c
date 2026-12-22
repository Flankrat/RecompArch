/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Runs one short program of test_mips_rules.py until it raises an exception, prints the registers.
 *   rules interpreter|compiled WORD,WORD... MEMORYWORD,...      (hex) */
#include <stdio.h>
#include <stdlib.h>

#include "mips_bus.h"
#include "r3000a_interp.h"
#include "mips_run.h"

void test_code_written(MipsState* s, uint32_t a) { MIPS_CODE_WRITTEN(s, a); }

#define X(name) extern const MipsPiece mips_piece_##name;
PIECES
#undef X

static void put(uint8_t* p, const char* words)
{
    for (; *words; p += 4)
    {
        char* end;
        const uint32_t v = (uint32_t)strtoul(words, &end, 16);
        p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
        words = *end ? end + 1 : end;
    }
}

int main(int argc, char** argv)
{
    static MipsState s;
    static TestConsole c;
    int i;
    if (argc != 4) return 2;
    c.ram = (uint8_t*)calloc(1, RAM_SIZE);
    s.user = &c;
    if (!mips_code_init(&s)) return 2;
    if (argv[1][0] == 'c')
    {
#define X(name) if (!mips_code_add(&s, &mips_piece_##name)) return 2;
        PIECES
#undef X
    }
    put(c.ram + 0x10000, argv[2]);
    put(c.ram + 0x100000, argv[3]);
    s.pc = 0x80010000u;
    s.npc = s.pc + 4;
    s.r[4] = 0x80100000u;
    /* the compiled run in one go, so leaving a block at the right moment is up to the code itself (after
     * the exception only empty memory runs: nothing changes) */
    if (argv[1][0] == 'c') mips_run(&s, 100);
    while (s.pc != 0x80000080u && s.pc != 0xBFC00180u && s.cycles < 100) mips_run(&s, s.cycles + 1);
    for (i = 0; i < 32; i++) printf("r%d=%x ", i, s.r[i]);
    for (i = 8; i < 15; i++) printf("c%d=%x ", i, s.cop0[i]);
    /* pc=: which part of memory it is in; g0: what a coprocessor command left */
    printf("pc=%x g0=%x ", s.pc >> 20, c.cop2[0]);
    printf("ran=%llx interpreted=%llx\n", (unsigned long long)s.cycles, (unsigned long long)s.interpreted);
    return 0;
}
