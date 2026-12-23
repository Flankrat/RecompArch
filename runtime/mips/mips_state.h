/* SPDX-License-Identifier: GPL-3.0-or-later */
/* mips_state.h: what recompiled MIPS code (tools/mips/emit.py) and the interpreter
 * (r3000a_interp.h) see of the console. Plain C99, no system headers but stdint.h. Written for
 * RecompArch; nothing in runtime/mips/ comes from an emulator.
 *
 * A console includes its own "bus" header, which may define any macro below before it includes
 * this file; what it leaves out gets the default here. It must supply the memory accesses:
 *
 *   MIPS_LD8 / LD16 / LD32(s, addr, left)          a value in the low bits, never sign-extended
 *   MIPS_ST8 / ST16 / ST32(s, addr, value, left)   (value: cut to its size, but for variants with the feature WHOLE_STORES)
 *
 * `left`: how many cycles of the current block are already charged but not run yet, so the exact
 * console time of the access is s->cycles - left (only hardware registers care).
 *
 * The state may be the console's own struct (an emulator core's, so that core's interpreter can
 * take over): define MIPS_STATE_FROM_CONSOLE, typedef MipsState, and the accessors R32, W32,
 * MIPS_HI, MIPS_LO; generated code uses nothing else but `pc`, `cycles`, `limit`, `pend_reg`,
 * `pend_val`, `code_ok`, `code_move` and `interp_next` by name.
 */
#ifndef RECOMPARCH_MIPS_STATE_H
#define RECOMPARCH_MIPS_STATE_H

#include <stdint.h>

/* the width of a general register: 32, or 64 for the later processors */
#ifndef MIPS_BITS
#define MIPS_BITS 32
#endif
#if MIPS_BITS == 64
typedef uint64_t MipsReg;
typedef int64_t MipsSigned;
#else
typedef uint32_t MipsReg;
typedef int32_t MipsSigned;
#endif

#ifndef MIPS_STATE_FROM_CONSOLE
typedef struct MipsState MipsState;
struct MipsState
{
    MipsReg r[32]; /* r[0] is always 0: nothing ever writes it */
    MipsReg hi, lo;
    uint32_t pc;       /* the next instruction */
    uint32_t npc;      /* the one after it (interpreter only: compiled code leaves only where it is pc + 4) */
    uint32_t slot;     /* 1: the instruction at pc is in a branch's delay slot (interpreter only) */
    uint32_t pend_reg; /* a load whose value the instruction at pc must not see yet (0: none) */
    uint32_t pend_val;
    uint32_t cop0[32];
    int64_t cycles;    /* console time in processor cycles */
    int64_t limit;     /* compiled code leaves at the first block that starts at or after this */
    uint8_t* code_ok;  /* per compiled function: 1 while memory still holds the bytes it was made from */
    uint32_t* code_move;  /* per piece: how far it lies from the address it was built for */
    uint32_t interp_next; /* 1: the instruction at pc is the interpreter's, whatever is compiled there */
    struct MipsCode* code;
    uint64_t interpreted; /* instructions the interpreter ran: the number to bring down */
    void* user;           /* the console's own */
};
#endif

typedef void (*MipsFn)(MipsState*);

/* registers. R32 / W32: the low half; a 32-bit result fills a 64-bit register sign-extended.
 * RFULL / WFULL: the whole register (used only when MIPS_BITS is 64). */
#define MIPS_SX32(v) ((MipsReg)(MipsSigned)(int32_t)(uint32_t)(v))
#ifndef R32
#define R32(n) ((uint32_t)s->r[n])
#define W32(n, v) (s->r[n] = MIPS_SX32(v))
#define RFULL(n) (s->r[n])
#define WFULL(n, v) (s->r[n] = (MipsReg)(v))
#define MIPS_HI (s->hi)
#define MIPS_LO (s->lo)
#endif

/* the fields a module's loader fills in, as instructions use them */
#define MIPS_HI16(v) (((v) + 0x8000u) & 0xFFFF0000u)
#define MIPS_LO16(v) ((uint32_t)(int32_t)(int16_t)(uint16_t)(v))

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
#endif
#ifndef MIPS_FAULTED
#define MIPS_FAULTED(s) 0
#endif
/* A call of the console's system through a stub in the program (flow.Program's `imports`). s->pc is
 * already the return address; the system may set another (a thread switch). */
#ifndef MIPS_IMPORT
#define MIPS_IMPORT(s, import) ((void)0)
#endif
/* the next instruction is for the interpreter (a variant's plug asked for it) */
#ifndef MIPS_TO_INTERPRETER
#define MIPS_TO_INTERPRETER(s) ((void)((s)->interp_next = 1))
#endif

/* Waits: where time passes besides an instruction's own cost. Written into the code of variants with the feature WAITS
 * (tools/mips/isa.py); a console that doesn't count one leaves it out. `left` as above.
 *   MIPS_LOAD_ALONE(s, a)       before a load from a that doesn't follow another load directly
 *   MIPS_OVERLAP(s, n)          n instructions have run while the last load was on its way: that time isn't lost
 *   MIPS_OVERLAP_AHEAD(s, n)    the next n will, where the code goes on
 *   MIPS_OVERLAP_LEFT(s, reg, fresh)  the code goes on where only the run knows, while register reg's load is on its way (fresh: the
 *                               load was the last instruction, so the next one doesn't count)
 *   MIPS_OVERLAP_TAKE(s)        at a function's entry: what MIPS_OVERLAP_LEFT kept, 0 if nothing; it is used up by this
 *   MIPS_OVERLAP_HERE(s, over, addr, named, here, n)  that load meets n instructions, `here` of them at addr, the others beyond a
 *                               jump; named: the registers each one names
 *   MIPS_OVERLAP_END(s)         something needed the last load's register: nothing more overlaps it
 *   MIPS_MULT_BUSY(s, a, left)  a multiplication by a begins; MULTU, DIV the same. MIPS_HILO_WAIT: its result is wanted
 *   MIPS_CACHE_LINE(s, addr)    instructions from addr on to the end of its 16 bytes are about to run; _AFTER_LOAD: a load just has.
 *                               MIPS_IS_CACHED: whether the one at addr is in the cache
 *   MIPS_LD32_COP2(s, a, left)  a word that goes to the geometry coprocessor. MIPS_COP2_WAIT: before it, that must have done its command */
#ifndef MIPS_LOAD_ALONE
#define MIPS_LOAD_ALONE(s, a) ((void)0)
#endif
#ifndef MIPS_OVERLAP
#define MIPS_OVERLAP(s, n) ((void)0)
#define MIPS_OVERLAP_AHEAD(s, n) ((void)0)
#define MIPS_OVERLAP_END(s) ((void)0)
#define MIPS_OVERLAP_LEFT(s, reg, fresh) ((void)0)
#define MIPS_OVERLAP_TAKE(s) 0u
#define MIPS_OVERLAP_HERE(s, over, addr, named, here, n) ((void)(named))
#endif
#ifndef MIPS_HILO_WAIT
#define MIPS_HILO_WAIT(s, left) ((void)0)
#define MIPS_MULT_BUSY(s, a, left) ((void)0)
#define MIPS_MULTU_BUSY(s, a, left) ((void)0)
#define MIPS_DIV_BUSY(s, left) ((void)0)
#endif
#ifndef MIPS_CACHE_LINE
#define MIPS_CACHE_LINE(s, addr) ((void)0)
#define MIPS_CACHE_LINE_AFTER_LOAD(s, addr) ((void)0)
#define MIPS_IS_CACHED(s, addr) 1
#endif
#ifndef MIPS_LD32_COP2
#define MIPS_LD32_COP2(s, a, left) MIPS_LD32(s, a, left)
#define MIPS_COP2_WAIT(s, left) ((void)0)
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
/* a field the console's loader fills in. kind: 'h' high half, 'l' low half, 'j' jump target, 'w' word */
typedef struct MipsReloc { uint32_t addr, target; char kind; } MipsReloc;
typedef struct MipsImport { uint32_t addr; const char* library; uint32_t number; } MipsImport;
/* one piece of code: the program, an overlay or a module. Pieces may share addresses: the bytes
 * decide. All addresses here are those it was built for. */
typedef struct MipsPiece
{
    const char* name;
    uint32_t* base; /* the piece's first index in code_ok, set when it is added */
    const MipsFuncInfo* funcs;
    const MipsRange* ranges; /* each function's ranges in address order */
    const MipsRange* sorted; /* all ranges in address order (two may share a delay slot) */
    const MipsEntry* entries; /* every address the dispatcher may enter at, in address order */
    uint32_t func_count, range_count, entry_count;
    uint32_t* number; /* its place in code_move, set when it is added */
    const MipsReloc* relocs; /* in address order */
    const MipsImport* imports;
    uint32_t reloc_count, import_count, big_endian;
} MipsPiece;

#endif
