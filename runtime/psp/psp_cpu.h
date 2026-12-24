/* SPDX-License-Identifier: GPL-3.0-or-later */
/* psp_cpu.h: what a PSP game's recompiled code (tools/psp/recompile.py) sees of the running console, and
 * what its library hands out. Plain C, no header but the compiler's own stdint.h: this is compiled on the
 * player's PC, where there is no C library.
 *
 * The console's processor state is PPSSPP's own (Core/MIPS/MIPS.h, commit 06d5847), so its interpreter can
 * go on with any instruction and the system part finds the registers where it expects them. The layout is
 * repeated here and compared with the real one when the console is built (families/psp/compiled.cpp).
 *
 * TIME. PPSSPP counts down: `down` is what is left of the time slice. The time is looked at before every
 * instruction, except inside a compiled block; the console's interpreter follows the same rule with the same
 * tables. So a game switches threads at the same instruction whether its code is compiled or interpreted. */
#ifndef RECOMPARCH_PSP_CPU_H
#define RECOMPARCH_PSP_CPU_H

#include <stdint.h>

typedef struct MipsState MipsState;
struct MipsImport;

/* what the console does for compiled code */
typedef struct PspCalls
{
    void (*import)(MipsState* s, uint32_t stub);                    /* a system function, through its stub in the program */
    void (*raise)(MipsState* s, uint32_t code, uint32_t pc, uint32_t slot); /* syscall and break */
    void (*interpret)(MipsState* s, uint32_t word);                 /* one instruction that isn't a jump */
    /* an access outside RAM and VRAM: the console says that the game did something impossible. 0 is loaded */
    void (*bad_access)(MipsState* s, uint32_t addr, uint32_t size, uint32_t store, uint32_t pc);
    void (*code_changed)(MipsState* s, uint32_t addr, uint32_t size);
    /* the vector unit's functions (vfpu_math.h), in one place for the game and the interpreter */
    uint32_t (*dot)(const uint32_t a[4], const uint32_t b[4]);
    uint32_t (*one[12])(uint32_t);      /* sin cos asin rcp sqrt rsqrt exp2 rexp2 log2 h2f f2h */
    void (*rnd_init)(uint32_t seed, uint32_t* rcx);
    uint32_t (*rnd)(uint32_t* rcx);
} PspCalls;

struct MipsState
{
    uint32_t r[32], f[32], v[128];
    union
    {
        uint32_t t[16];                 /* (PPSSPP's: only its translators use them, and we don't use those) */
        struct
        {
            uint8_t* code_ok;           /* mips_state.h */
            uint32_t* code_move;
            struct MipsCode* code;
            uint8_t* mem;               /* console address 0 */
            const PspCalls* calls;
            int32_t floor;              /* compiled code leaves when `down` is below this */
            uint32_t ram_end;           /* 08000000 + how much RAM the console has */
        };
    };
    uint32_t ctrl[16];                  /* the vector unit's control registers */
    union { uint32_t vt[16], cop0[16]; }; /* (cop0: named by shared code that never runs here) */
    uint32_t pad;
    uint32_t pc, lo, hi, fcr31, fcond, other;
    uint32_t next_pc;
    int32_t down;
    uint32_t in_slot;                   /* (only its lowest byte) */
    uint32_t ll;
};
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

#define PSP_NEVER 0x7FFFFFFF            /* floor: leave at the next look at the time */
#define MIPS_CYCLES(s, n) ((s)->down -= (n))
#define MIPS_CHECK(s, addr) \
    do { if (__builtin_expect((s)->down < (s)->floor, 0)) { (s)->pc = (addr); return; } } while (0)
#define MIPS_CODE_STOP(s) ((void)((s)->floor = PSP_NEVER))
#define MIPS_ALIGN_CHECK 0              /* (looked at together with the address) */
#define MIPS_TO_INTERPRETER(s) ((void)0) /* (the waiting vector prefix says so itself) */
#define MIPS_MUST_INTERPRET(s) ((s)->ctrl[0] != 0xE4 || (s)->ctrl[1] != 0xE4 || (s)->ctrl[2] != 0)

/* ---- memory. RAM first, everything else out of line. An impossible access is told to the console, which ends
 * the game at the next look at the time; until then 0 is loaded and nothing is stored */
#define PSP_PLACE_VRAM(a) (((a) & 0x3F800000u) == 0x04000000u && (a) < 0x80000000u)
#define PSP_PLACE_SCRATCH(a) (((a) & 0xBFFFC000u) == 0x00010000u)
#define PSP_IN_RAM(a, align) __builtin_expect(((a) & (0x3E000000u | (align))) == 0x08000000u, 1)

static inline int psp_is_memory(const MipsState* s, uint32_t a, uint32_t size)
{
    if (a & (size - 1)) return 0;
    if ((a & 0x3E000000u) == 0x08000000u || PSP_PLACE_VRAM(a) || PSP_PLACE_SCRATCH(a)) return 1;
    return (a & 0x3F000000u) >= 0x08000000u && (a & 0x3F000000u) < s->ram_end;
}
static __attribute__((noinline, unused)) uint32_t psp_load_far(MipsState* s, uint32_t a, uint32_t size, uint32_t pc)
{
    uint32_t v = 0, i;
    if (!psp_is_memory(s, a, size)) { s->calls->bad_access(s, a, size, 0, pc); return 0; }
    for (i = 0; i < size; i++) v |= (uint32_t)s->mem[a + i] << 8 * i;
    return v;
}
static __attribute__((noinline, unused)) void psp_store_far(MipsState* s, uint32_t a, uint32_t v, uint32_t size, uint32_t pc)
{
    uint32_t i;
    if (!psp_is_memory(s, a, size)) { s->calls->bad_access(s, a, size, 1, pc); return; }
    for (i = 0; i < size; i++) s->mem[a + i] = (uint8_t)(v >> 8 * i);
}
static inline uint32_t psp_ld8(MipsState* s, uint32_t a, uint32_t pc) { return PSP_IN_RAM(a, 0u) ? s->mem[a] : psp_load_far(s, a, 1, pc); }
static inline uint32_t psp_ld16(MipsState* s, uint32_t a, uint32_t pc)
{
    uint16_t v;
    if (!PSP_IN_RAM(a, 1u)) return psp_load_far(s, a, 2, pc);
    __builtin_memcpy(&v, s->mem + a, 2);
    return v;
}
static inline uint32_t psp_ld32(MipsState* s, uint32_t a, uint32_t pc)
{
    uint32_t v;
    if (!PSP_IN_RAM(a, 3u)) return psp_load_far(s, a, 4, pc);
    __builtin_memcpy(&v, s->mem + a, 4);
    return v;
}
static inline void psp_st8(MipsState* s, uint32_t a, uint32_t v, uint32_t pc)
{
    if (PSP_IN_RAM(a, 0u)) s->mem[a] = (uint8_t)v; else psp_store_far(s, a, v, 1, pc);
}
static inline void psp_st16(MipsState* s, uint32_t a, uint32_t v, uint32_t pc)
{
    const uint16_t half = (uint16_t)v;
    if (PSP_IN_RAM(a, 1u)) __builtin_memcpy(s->mem + a, &half, 2); else psp_store_far(s, a, v, 2, pc);
}
static inline void psp_st32(MipsState* s, uint32_t a, uint32_t v, uint32_t pc)
{
    if (PSP_IN_RAM(a, 3u)) __builtin_memcpy(s->mem + a, &v, 4); else psp_store_far(s, a, v, 4, pc);
}

#ifndef PSP_HOST
/* Where an access stands in the program: known for the ordinary loads and stores (MIPS_AT comes before each,
 * inside its own pair of braces), 0 for those of the float and vector unit. Costs nothing unless it is needed. */
enum { psp_at = 0, D = 0 /* (a program that doesn't move) */ };
#define MIPS_AT(s, addr, slot) const uint32_t psp_at = (addr)
#define MIPS_LD8(s, a, left) psp_ld8(s, a, psp_at)
#define MIPS_LD16(s, a, left) psp_ld16(s, a, psp_at)
#define MIPS_LD32(s, a, left) psp_ld32(s, a, psp_at)
#define MIPS_ST8(s, a, v, left) psp_st8(s, a, v, psp_at)
#define MIPS_ST16(s, a, v, left) psp_st16(s, a, v, psp_at)
#define MIPS_ST32(s, a, v, left) psp_st32(s, a, v, psp_at)
#define MIPS_ALIGN16(s, a) do { if ((a) & 15u) (s)->calls->bad_access(s, a, 16, 0, psp_at); } while (0)
#define MIPS_CODE_CHANGED(s, a, len) (s)->calls->code_changed(s, a, len)
#define MIPS_INTERP(s, word) (s)->calls->interpret(s, word)
#define MIPS_IMPORT(s, which) (s)->calls->import(s, (which)->addr + D)
#endif

#include "mips/mips_state.h"
#include "mips/mips_ops.h"
#include "psp/allegrex_ops.h"
#include "psp/fpu_ops.h"
#include "psp/vfpu_ops.h"

#ifndef PSP_HOST
#define vfpu_dot(a, b) s->calls->dot(a, b)
#define vfpu_sin(x) s->calls->one[0](x)
#define vfpu_cos(x) s->calls->one[1](x)
#define vfpu_asin(x) s->calls->one[2](x)
#define vfpu_rcp(x) s->calls->one[3](x)
#define vfpu_sqrt(x) s->calls->one[4](x)
#define vfpu_rsqrt(x) s->calls->one[5](x)
#define vfpu_exp2(x) s->calls->one[6](x)
#define vfpu_rexp2(x) s->calls->one[7](x)
#define vfpu_log2(x) s->calls->one[8](x)
#define vfpu_h2f(x) s->calls->one[9](x)
#define vfpu_f2h(x) s->calls->one[10](x)
#define vrnd_init(seed, rcx) s->calls->rnd_init(seed, rcx)
#define vrnd_generate(rcx) s->calls->rnd(rcx)
static inline void mips_raise(MipsState* s, uint32_t code, uint32_t pc, uint32_t slot, uint32_t cop)
{
    (void)cop;
    s->calls->raise(s, code, pc, slot);
}
#endif

/* ---- what a game's library hands out */
#define PSP_LIBRARY_ABI 1
#define PSP_LIBRARY_EXPORT "recomp_psp_game"
typedef struct PspModuleCode
{
    const char* name;       /* the module's own name, as the console reads it from the file */
    uint32_t info;          /* where its module info lies, in the addresses it was built for: tells how far it was moved */
    uint32_t start, size;   /* the memory it takes, in the same addresses */
    const MipsPiece* piece;
} PspModuleCode;
typedef struct PspLibrary
{
    uint32_t abi, count;
    const PspModuleCode* modules;
} PspLibrary;
typedef const PspLibrary* (*PspGetLibrary)(uint32_t abi);

#endif
