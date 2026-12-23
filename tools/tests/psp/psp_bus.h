/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A made-up PSP for the tests: the processor's registers and 1 MB of memory. Nothing else of the console. */
#ifndef PSP_TEST_BUS_H
#define PSP_TEST_BUS_H

#include <stdint.h>
#include <string.h>

#define RAM_BASE 0x08800000u
#define RAM_SIZE 0x100000u
#define RAM_AT(a) ((a) & (RAM_SIZE - 1))

typedef struct MipsState
{
    uint32_t r[32], hi, lo;
    uint32_t v[128], ctrl[16], f[32], fcr31, fcond, ll;
    uint32_t pc, pend_reg, pend_val, interp_next;
    int64_t cycles, limit;
    uint8_t* code_ok;
    uint32_t* code_move;
    struct MipsCode* code;
    uint8_t* ram;
    uint32_t cop0[32]; /* (the shared part names it in checks that are off here) */
    uint32_t stopped; /* stopped: the program's `break` was reached */
} MipsState;
#define MIPS_STATE_FROM_CONSOLE

#define R32(n) (s->r[n])
#define W32(n, value) (s->r[n] = (uint32_t)(value))
#define MIPS_HI (s->hi)
#define MIPS_LO (s->lo)
#define MIPS_V(n) (s->v[n])
#define MIPS_VCTRL(n) (s->ctrl[n])
#define MIPS_F(n) (s->f[n])
#define MIPS_FCR31 (s->fcr31)
#define MIPS_FCOND (s->fcond)
#define MIPS_LLBIT (s->ll)

/* (every byte finds its own place, so that an access at the very end goes on at the start and not past the memory) */
static inline uint32_t test_load(MipsState* s, uint32_t a, uint32_t size) { uint32_t v = 0, i; for (i = 0; i < size; i++) v |= (uint32_t)s->ram[RAM_AT(a + i)] << 8 * i; return v; }
static inline void test_store(MipsState* s, uint32_t a, uint32_t v, uint32_t size) { uint32_t i; for (i = 0; i < size; i++) s->ram[RAM_AT(a + i)] = (uint8_t)(v >> 8 * i); }
#define MIPS_LD8(s, a, left) test_load(s, a, 1)
#define MIPS_LD16(s, a, left) test_load(s, a, 2)
#define MIPS_LD32(s, a, left) test_load(s, a, 4)
#define MIPS_ST8(s, a, v, left) test_store(s, a, v, 1)
#define MIPS_ST16(s, a, v, left) test_store(s, a, v, 2)
#define MIPS_ST32(s, a, v, left) test_store(s, a, v, 4)
#define MIPS_ALIGN16(s, a) ((void)(a))
#define MIPS_ALIGN_CHECK 0
#define MIPS_CODE_CHANGED(s, a, len) ((void)(a))
#define MIPS_INTERP(s, word) test_interpret(s, word) /* one instruction that isn't a jump */
void test_interpret(MipsState* s, uint32_t word);

struct MipsImport;
#define MIPS_IMPORT(s, import) test_import(s, import)
void test_import(MipsState* s, const struct MipsImport* import);

/* a waiting vector prefix: compiled blocks count on there being none (tools/mips/vfpu.py) */
#define MIPS_MUST_INTERPRET(s) ((s)->ctrl[0] != 0xE4 || (s)->ctrl[1] != 0xE4 || (s)->ctrl[2] != 0)

#define MIPS_CODE_PTR(s, a, len) ((s)->ram + RAM_AT(a))
#define MIPS_CODE_LINE(a) (RAM_AT(a) >> 4)
#define MIPS_CODE_LINES (RAM_SIZE >> 4)

#include "mips/mips_state.h"
#include "mips/mips_ops.h"
#include "psp/allegrex_ops.h"
#include "psp/fpu_ops.h"
#include "psp/vfpu_ops.h"

/* syscall and break: on a PSP the system's; here the program is over */
static inline void mips_raise(MipsState* s, uint32_t code, uint32_t pc, uint32_t slot, uint32_t cop)
{
    (void)code; (void)slot; (void)cop;
    s->pc = pc;
    s->stopped = 1;
    s->limit = s->cycles;
}
#endif
