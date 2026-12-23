/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A made-up console for the MIPS tests: 2 MB of memory seen at every address, a coprocessor 2 that
 * only mixes numbers, and a running hash of every store and coprocessor command, so two runs that
 * did the same things in the same order at the same console time have the same hash. */
#ifndef MIPS_TEST_BUS_H
#define MIPS_TEST_BUS_H

#include <stdint.h>
#include <string.h>

#define RAM_SIZE 0x200000u
#define RAM_AT(a) ((a) & (RAM_SIZE - 1))
/* TEST_BIG (writer.c): a big-endian processor; memory still holds its bytes in address order */
#ifdef TEST_BIG
#define TEST_BYTE(i, size) ((size) - 1 - (i))
#else
#define TEST_BYTE(i, size) (i)
#endif

typedef struct TestConsole
{
    uint8_t* ram;
    uint32_t cop2[32], ctrl2[32];
    uint64_t trace; /* hash of what left the processor */
    /* TEST_HOLD_CODE_STORES (lockstep.c): stores into the area that holds code wait here until the test
     * lets them through between two stops: a real processor goes on with what its instruction cache holds, and where exactly
     * new code shows without a flush isn't something the two runs have to agree on. */
    struct { uint32_t addr, value, size; } held[64];
    unsigned held_count;
} TestConsole;
#define TEST_IS_CODE(a) (RAM_AT(a) - 0x10000u < 0x10000u || RAM_AT(a) < 0x100u)

#define MIPS_COP2_READ(s, reg, left) (con(s)->cop2[reg])
#define MIPS_COP2_WRITE(s, reg, value, left) (con(s)->cop2[reg] = (value))
#define MIPS_COP2_CTRL_READ(s, reg, left) (con(s)->ctrl2[reg])
#define MIPS_COP2_CTRL_WRITE(s, reg, value, left) (con(s)->ctrl2[reg] = (value))
#define MIPS_COP2_OP(s, word, left) test_cop2(s, word, left)

#define MIPS_LD8(s, a, left) test_ld8(s, a)
#define MIPS_LD16(s, a, left) test_ld16(s, a)
#define MIPS_LD32(s, a, left) test_ld32(s, a)
#define MIPS_ST8(s, a, v, left) test_st(s, a, (v) & 0xFFu, 1, left)
#define MIPS_ST16(s, a, v, left) test_st(s, a, (v) & 0xFFFFu, 2, left)
#define MIPS_ST32(s, a, v, left) test_st(s, a, v, 4, left)
#define MIPS_FETCH(s, a, out) (*(out) = test_ld32(s, a), 1)

#define MIPS_CODE_PTR(s, a, len) (con(s)->ram + RAM_AT(a))
#define MIPS_CODE_LINE(a) (RAM_AT(a) >> 4)
#define MIPS_CODE_LINES (RAM_SIZE >> 4)

#include "mips_state.h"

static inline TestConsole* con(MipsState* s) { return (TestConsole*)s->user; }
static inline void test_note(MipsState* s, uint64_t v) { con(s)->trace = (con(s)->trace ^ v) * 0x100000001B3ull; }
static inline uint32_t test_ld8(MipsState* s, uint32_t a) { return con(s)->ram[RAM_AT(a)]; }
/* Each byte's address is worked out on its own: after the last byte of memory comes the first again. An
 * interrupt at FFFFFFFF, say, reads the word there (mips_run.h) before that address can fail as a jump's. */
static inline uint32_t test_ld16(MipsState* s, uint32_t a)
{
    return test_ld8(s, a + TEST_BYTE(0, 2)) | test_ld8(s, a + TEST_BYTE(1, 2)) << 8;
}
static inline uint32_t test_ld32(MipsState* s, uint32_t a)
{
    return test_ld8(s, a + TEST_BYTE(0, 4)) | test_ld8(s, a + TEST_BYTE(1, 4)) << 8 | test_ld8(s, a + TEST_BYTE(2, 4)) << 16 |
           test_ld8(s, a + TEST_BYTE(3, 4)) << 24;
}
void test_code_written(MipsState* s, uint32_t a); /* the test's: MIPS_CODE_WRITTEN */
static inline void test_st(MipsState* s, uint32_t a, uint32_t v, unsigned size, int left)
{
    unsigned i;
    test_note(s, (uint64_t)a << 32 | v);
    test_note(s, (uint64_t)(s->cycles - left) << 3 | size);
#ifdef TEST_HOLD_CODE_STORES
    if (TEST_IS_CODE(a))
    {
        const unsigned n = con(s)->held_count;
        if (n < 64) { con(s)->held[n].addr = a; con(s)->held[n].value = v; con(s)->held[n].size = size; con(s)->held_count++; }
        return;
    }
#endif
    for (i = 0; i < size; i++) con(s)->ram[RAM_AT(a + i)] = (uint8_t)(v >> 8 * TEST_BYTE(i, size));
#ifndef TEST_HOLD_CODE_STORES
    test_code_written(s, a);
#endif
}
static inline void test_cop2(MipsState* s, uint32_t w, int left)
{
    int i;
    uint32_t x = w;
    for (i = 0; i < 32; i++) x = x * 1664525u + con(s)->cop2[i] + con(s)->ctrl2[i];
    con(s)->cop2[w & 31] = x;
    test_note(s, (uint64_t)(s->cycles - left) << 32 | x);
}
#endif
