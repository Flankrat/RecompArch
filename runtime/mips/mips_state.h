/* SPDX-License-Identifier: GPL-3.0-or-later */
/* mips_state.h: what recompiled MIPS code (tools/mips/emit.py) and the interpreter
 * (r3000a_interp.h) see of the console. Plain C99, no system headers but stdint.h. Written for
 * RecompArch; nothing in runtime/mips/ comes from an emulator.
 *
 * A console includes its own "bus" header, which may define any macro below before it includes
 * this file; what it leaves out gets the default here. It must supply the memory accesses:
 *
 *   MIPS_LD8 / LD16 / LD32(s, addr, left)          a value in the low bits, never sign-extended
 *   MIPS_ST8 / ST16 / ST32(s, addr, value, left)
 *
 * `left`: how many cycles of the current block are already charged but not run yet, so the exact
 * console time of the access is s->cycles - left (only hardware registers care).
 *
 * The state may be the console's own struct (an emulator core's, so that core's interpreter can
 * take over): define MIPS_STATE_FROM_CONSOLE, typedef MipsState, and the accessors R32, W32,
 * MIPS_HI, MIPS_LO; generated code uses nothing else but `pc`, `cycles`, `limit`, `pend_reg`,
 * `pend_val` and `code_ok` by name.
 */
#ifndef RECOMPARCH_MIPS_STATE_H
#define RECOMPARCH_MIPS_STATE_H

#include <stdint.h>

#ifndef MIPS_STATE_FROM_CONSOLE
typedef struct MipsState MipsState;
struct MipsState
{
    uint32_t r[32]; /* r[0] is always 0: nothing ever writes it */
    uint32_t hi, lo;
    uint32_t pc;       /* the next instruction */
    uint32_t npc;      /* the one after it (interpreter only: compiled code leaves only where it is pc + 4) */
    uint32_t slot;     /* 1: the instruction at pc is in a branch's delay slot (interpreter only) */
    uint32_t pend_reg; /* a load whose value the instruction at pc must not see yet (0: none) */
    uint32_t pend_val;
    uint32_t cop0[32];
    int64_t cycles;    /* console time in processor cycles */
    int64_t limit;     /* compiled code leaves at the first block that starts at or after this */
    uint8_t* code_ok;  /* per compiled function: 1 while memory still holds the bytes it was made from */
    struct MipsCode* code;
    uint64_t interpreted; /* instructions the interpreter ran: the number to bring down */
    void* user;           /* the console's own */
};
#endif

typedef void (*MipsFn)(MipsState*);

/* registers */
#ifndef R32
#define R32(n) (s->r[n])
#define W32(n, v) (s->r[n] = (uint32_t)(v))
#define MIPS_HI (s->hi)
#define MIPS_LO (s->lo)
#endif

/* time: a block charges its whole cost at its start; a trap in the middle gives the rest back */
#ifndef MIPS_CYCLES
#define MIPS_CYCLES(s, n) ((s)->cycles += (n))
#endif
/* at the start of every block: leave when the time slice is over */
#ifndef MIPS_CHECK
#define MIPS_CHECK(s, addr) \
    do { if ((s)->cycles >= (s)->limit) { (s)->pc = (addr); return; } } while (0)
#endif

/* Before a memory access: where it is, for consoles whose accesses can fault (a TLB miss); after
 * it: whether it did, and compiled code must leave with everything before it done. The
 * PlayStations' can't: nothing. */
#ifndef MIPS_AT
#define MIPS_AT(s, addr, slot) ((void)0)
#define MIPS_FAULTED(s) 0
#endif
/* 1: halfword and word accesses check their alignment (every console with the R3000A) */
#ifndef MIPS_ALIGN_CHECK
#define MIPS_ALIGN_CHECK 1
#endif

/* exception codes of the R3000A (Cause bits 2-6) */
#define MIPS_EXC_INT 0
#define MIPS_EXC_ADEL 4 /* address error: load or fetch */
#define MIPS_EXC_ADES 5 /* address error: store */
#define MIPS_EXC_IBE 6
#define MIPS_EXC_DBE 7
#define MIPS_EXC_SYS 8
#define MIPS_EXC_BP 9
#define MIPS_EXC_RI 10 /* reserved instruction */
#define MIPS_EXC_CPU 11 /* coprocessor unusable */
#define MIPS_EXC_OV 12

/* system coprocessor registers of the R3000A */
#define MIPS_C0_BADVADDR 8
#define MIPS_C0_STATUS 12
#define MIPS_C0_CAUSE 13
#define MIPS_C0_EPC 14
#define MIPS_C0_PRID 15

/* the coprocessors: the geometry coprocessor is the console's (tools/mips/isa.py GTE_ROWS) */
#ifndef MIPS_COP2_OP
#define MIPS_COP2_READ(s, reg, left) 0u
#define MIPS_COP2_WRITE(s, reg, value, left) ((void)0)
#define MIPS_COP2_CTRL_READ(s, reg, left) 0u
#define MIPS_COP2_CTRL_WRITE(s, reg, value, left) ((void)0)
#define MIPS_COP2_OP(s, word, left) ((void)0)
#endif

/* leaving for another compiled function without growing the host's stack: games switch threads by
 * loading registers, so a call is a jump here. A compiler without a promise of tail calls returns
 * to the dispatcher instead, which finds the function by its address. */
#if defined(__clang__) && defined(__has_attribute)
#if __has_attribute(musttail)
#define MIPS_TAIL(call) __attribute__((musttail)) return call
#endif
#endif
#ifndef MIPS_TAIL
#define MIPS_TAIL(call) return
#endif
#define MIPS_GO(s, addr, ok_index, fn)                \
    do {                                              \
        (s)->pc = (addr);                             \
        if ((s)->code_ok[ok_index] == 1) MIPS_TAIL(fn(s)); \
        return;                                       \
    } while (0)

/* leaves with a load still on its way: the instruction at `addr` may read the old value */
#define MIPS_LEAVE_PENDING(s, addr, reg, value) \
    do {                                        \
        (s)->pc = (addr);                       \
        (s)->pend_reg = (reg);                  \
        (s)->pend_val = (value);                \
        return;                                 \
    } while (0)

/* ---- compiled code's tables (written by emit.py, read by mips_code.h) ---- */
typedef struct MipsFuncInfo
{
    MipsFn fn;
    uint32_t hash;         /* mips_hash_words over its ranges: the bytes it was made from */
    uint32_t range, count; /* its ranges in MipsPiece.ranges */
} MipsFuncInfo;
typedef struct MipsRange { uint32_t lo, hi, func; } MipsRange;
typedef struct MipsEntry { uint32_t addr, func; } MipsEntry;
/* one piece of code: the program, or an overlay. Pieces may share addresses: the bytes decide. */
typedef struct MipsPiece
{
    const char* name;
    uint32_t* base; /* the piece's first index in code_ok, set when it is added */
    const MipsFuncInfo* funcs;
    const MipsRange* ranges; /* each function's ranges in address order */
    const MipsRange* sorted; /* all ranges in address order (two may share a delay slot) */
    const MipsEntry* entries; /* every address the dispatcher may enter at, in address order */
    uint32_t func_count, range_count, entry_count;
} MipsPiece;

#endif
