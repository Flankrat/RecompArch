/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Runs the test module (programs.c) where the "loader" put it, with the three functions it asks its
 * system for, and prints the numbers it hands out.
 *
 *   run_program IMAGE ADDRESS ENTRY DISTANCE     (numbers in hex; DISTANCE from where it was built for) */
#include <stdio.h>
#include <stdlib.h>

#include "psp_bus.h"
#include "mips/mips_code.h"

#define EXIT (RAM_BASE + 0x40)

extern const MipsPiece mips_piece_main;
static unsigned calls;

void test_interpret(MipsState* s, uint32_t word) { (void)s; printf("nothing can interpret %08x here\n", word); exit(3); }
void test_import(MipsState* s, const MipsImport* i)
{
    calls++;
    if (strcmp(i->library, "TestSystem")) { printf("asked for %s\n", i->library); exit(3); }
    switch (i->number)
    {
    case 0x11110001: printf("%08x\n", s->r[4]); break;
    case 0x11110002: s->pc = EXIT; break;                    /* the system goes on somewhere else */
    case 0x11110003: s->f[0] = fp_mul(s->f[12], 0x3F000000u, 0); break;
    default: printf("asked for %08x\n", i->number); exit(3);
    }
}

int main(int argc, char** argv)
{
    static MipsState s;
    FILE* f;
    uint32_t at, stops = 0;
    if (argc != 5 || !(f = fopen(argv[1], "rb"))) return 2;
    s.ram = (uint8_t*)calloc(1, RAM_SIZE);
    at = RAM_AT((uint32_t)strtoul(argv[2], NULL, 16));
    if (!fread(s.ram + at, 1, RAM_SIZE - at, f)) return 2;
    fclose(f);
    if (!mips_code_init(&s) || !mips_code_add_at(&s, &mips_piece_main, (uint32_t)strtoul(argv[4], NULL, 16))) return 2;
    s.pc = (uint32_t)strtoul(argv[3], NULL, 16);
    s.ctrl[0] = s.ctrl[1] = 0xE4;
    s.r[29] = RAM_BASE + 0xF0000;
    while (s.pc != EXIT && !s.stopped && s.cycles < 100000000)
    {
        const MipsFn fn = mips_code_find(&s, s.pc);
        if (!fn) { printf("no code for %08x\n", s.pc); return 1; }
        s.limit = s.cycles + 100;
        fn(&s);
        stops++;
    }
    printf("ran %lld cycles, %u stops, %u system calls\n", (long long)s.cycles, stops, calls);
    return s.pc != EXIT;
}
