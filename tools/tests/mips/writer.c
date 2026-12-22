/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Runs one short program of test_mips_writer.py as compiled code only: it stops where the interpreter would
 * have to take over. Prints what the code asked the console for, then the registers.
 *   writer PIECE DISTANCE START BYTES REGISTER=VALUE...      (hex) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* loads at 0xE0000000 and up fault, as at an address no page is mapped to */
static unsigned at_pc, at_slot;
static int faulted;
#define MIPS_AT(s, addr, slot) (at_pc = (addr), at_slot = (slot))
#define MIPS_FAULTED(s) faulted
#define MIPS_IMPORT(s, import) test_import(s, import)
#include "mips_bus.h"
#undef MIPS_LD32
#define MIPS_LD32(s, a, left) ((a) >= 0xE0000000u ? test_fault(s, left) : test_ld32(s, a))
static uint32_t test_fault(MipsState* s, int left)
{
    printf("fault=%x/%x@%x ", at_pc, at_slot, (unsigned)s->cycles - (unsigned)left);
    s->pc = 0x80000080u;
    faulted = 1;
    return 0;
}
static void test_import(MipsState* s, const MipsImport* i)
{
    printf("import=%s/%x@%x ", i->library, (unsigned)i->number, (unsigned)s->pc);
    s->r[2] = i->number + s->r[4];
    if (i->number == 0x99) s->pc += 8; /* another thread's turn */
}
/* a system call done natively: it goes on at s->pc unless it says otherwise */
static void test_call(MipsState* s, int left)
{
    printf("call=%x@%x ", (unsigned)s->pc, (unsigned)s->cycles - (unsigned)left);
    s->r[2]++;
}

static int stopped;
#define MIPS_INTERP_STEP(s) (stopped = 1, (s)->cycles += 1000000)
#include "mips_run.h"
void test_code_written(MipsState* s, uint32_t a) { MIPS_CODE_WRITTEN(s, a); }
#include "all_pieces.h"

int main(int argc, char** argv)
{
    static MipsState s;
    static TestConsole c;
    const char* p;
    uint32_t distance, at, s0, again = 0;
    int i;
    if (argc < 5) return 2;
    c.ram = (uint8_t*)calloc(1, RAM_SIZE);
    s.user = &c;
    if (!mips_code_init(&s)) return 2;
    distance = (uint32_t)strtoul(argv[2], NULL, 16);
    for (i = 0; test_pieces[i]; i++)
        if (!strcmp(test_pieces[i]->name, argv[1]) && !mips_code_add_at(&s, test_pieces[i], distance)) return 2;
    s.pc = (uint32_t)strtoul(argv[3], NULL, 16);
    s.npc = s.pc + 4;
    s0 = s.pc;
    for (p = argv[4], at = RAM_AT(s.pc); *p; p += 2, at++)
    {
        char two[3] = { p[0], p[1], 0 };
        c.ram[at] = (uint8_t)strtoul(two, NULL, 16);
    }
    for (i = 5; i < argc; i++)
    {
        char* end;
        const uint32_t n = (uint32_t)strtoul(argv[i], &end, 16);
        const uint64_t v = strtoull(end + 1, NULL, 16);
        if (n < 32) s.r[n] = (MipsReg)v;
        else if (n == 0xDE) again = (uint32_t)v;
        else if (n == 0xE0) s.cop0[14] = (uint32_t)v;
        else test_st(&s, n, (uint32_t)v, 4, 0);
    }
    while (!stopped && s.pc != 0x80000080u) mips_run(&s, s.cycles + 100);
    if (again) /* it is loaded and run somewhere else; what lies at the old place isn't its code any more */
    {
        for (i = 0; test_pieces[i]; i++)
            if (!strcmp(test_pieces[i]->name, argv[1]) && !mips_code_add_at(&s, test_pieces[i], again)) return 2;
        for (p = argv[4], at = 0; *p; p += 2, at++) c.ram[RAM_AT(s0 - distance + again) + at] = c.ram[RAM_AT(s0) + at];
        stopped = 0;
        s.pc = s0 - distance + again;
        while (!stopped && s.pc != 0x80000080u) mips_run(&s, s.cycles + 100);
        stopped = 0;
        s.pc = s0;
        while (!stopped && s.pc != 0x80000080u) mips_run(&s, s.cycles + 100);
    }
    for (i = 0; i < 32; i++) printf("r%d=%llx ", i, (unsigned long long)s.r[i]);
    printf("hi=%llx lo=%llx pc=%x cycles=%x cause=%x epc=%x\n", (unsigned long long)s.hi, (unsigned long long)s.lo, (unsigned)s.pc,
           (unsigned)(s.cycles % 1000000), (unsigned)s.cop0[13] >> 2 & 31, (unsigned)s.cop0[14]);
    return 0;
}
