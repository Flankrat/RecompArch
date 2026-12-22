/* SPDX-License-Identifier: GPL-3.0-or-later */
/* gbr_abi.h: what a recompiled Game Boy game's code and the program agree on.
 *
 * tools/gameboy/gb_recomp.py turns the game's SM83 machine code into C functions that include
 * only this file. The code does the processor's own work (registers, flags, jumps) itself and
 * asks the console for everything that takes time or touches memory, through the GbrHost table.
 * Every call below is one machine cycle (4 clock ticks) in the order the real processor makes
 * them, so the picture, sound and timers move on between them exactly as on the console, also
 * in the middle of an instruction. Nothing here knows which emulator core supplies the hardware
 * (gb_exec.c: SameBoy's) or how fast it is.
 *
 * Plain C without the C library: the code is built freestanding, as GameCube/Wii game code is.
 * The processor is reached through the pointer each function gets, never through globals, so two
 * Game Boys can run in one program (the link cable). */
#ifndef RECOMP_GBR_ABI_H
#define RECOMP_GBR_ABI_H

#include "../retro/retro_abi.h"

#define GBR_ABI 2

typedef struct GbrCtx GbrCtx;

typedef struct GbrHost
{
    /* Between two instructions: finishes the last one, then fetches the opcode byte `op` at
     * `pc`. Not 0: something needs the console's attention first (an interrupt, a finished
     * picture, a DMA copy, another ROM bank...): nothing was fetched, pc is stored, and the
     * function must return. */
    int (*next)(GbrCtx* c, uint16_t pc, uint8_t op);
    void (*imm)(GbrCtx* c, uint16_t pc, uint8_t value); /* fetches a later byte of the instruction */
    uint8_t (*rd)(GbrCtx* c, uint16_t addr);
    void (*wr)(GbrCtx* c, uint16_t addr, uint8_t value);
    void (*idle)(GbrCtx* c);                 /* a cycle without memory access                        */
    void (*oam)(GbrCtx* c, uint16_t addr);   /* the same, with a 16-bit register on the address bus:
                                              * on the original Game Boy this can damage sprite memory */
    void (*ei)(GbrCtx* c);                   /* interrupts on after the next instruction              */
} GbrHost;

struct GbrCtx
{
    uint16_t* r;      /* AF BC DE HL SP PC: the core's own registers, so the interpreter can take
                       * over (and hand back) between any two instructions */
    uint8_t* ime;     /* interrupts on */
    const GbrHost* h;
    void* owner;      /* the host's */
};

/* One compiled function (a RetroFunc's fn): it can be entered at every instruction in it, label
 * being that entry's index. Its place is the ROM offset (bank * 0x4000 + the address inside the
 * bank), or the address for code in RAM. So after an interrupt or a stay in the interpreter,
 * compiled code takes over again at once. */
typedef void (*GbrFn)(GbrCtx* c, uint32_t label);

typedef struct GbrGame
{
    uint32_t abi;            /* GBR_ABI */
    uint32_t rom_size;
    uint32_t rom_crc32;      /* the ROM the code was made from: it fits no other */
    uint32_t func_count;
    const RetroFunc* const* funcs;
    uint32_t piece_count;
    const RetroPiece* const* pieces;   /* code that runs from RAM, seen while the game was played */
    uint32_t instructions;   /* how many instructions were compiled (for reports) */
} GbrGame;

/* What a game's library exports, under this name */
typedef const GbrGame* (*GbrGetGame)(void);
#define GBR_LIBRARY_EXPORT "recomp_gb_game"

/* ---- what the generated code is written with ---- */

#define AF r[0]
#define BC r[1]
#define DE r[2]
#define HL r[3]
#define SP r[4]
#define PC r[5]
#define HI(x) ((uint8_t)((x) >> 8))
#define LO(x) ((uint8_t)(x))
#define SETHI(x, v) ((x) = (uint16_t)(((x) & 0x00FF) | ((uint16_t)(uint8_t)(v) << 8)))
#define SETLO(x, v) ((x) = (uint16_t)(((x) & 0xFF00) | (uint8_t)(v)))

enum { GBR_Z = 0x80, GBR_N = 0x40, GBR_H = 0x20, GBR_C = 0x10 };

#define GBR_INLINE static inline __attribute__((always_inline, unused))

/* A and the flags after an 8-bit addition or subtraction (cp: the flags only) */
GBR_INLINE uint16_t gbr_add(uint16_t af, uint8_t v, uint32_t carry)
{
    const uint32_t a = af >> 8, s = a + v + carry;
    return (uint16_t)((s & 0xFF) << 8 | ((s & 0xFF) ? 0 : GBR_Z) | (((a & 15) + (v & 15) + carry) > 15 ? GBR_H : 0) |
                      (s > 0xFF ? GBR_C : 0));
}
GBR_INLINE uint16_t gbr_sub(uint16_t af, uint8_t v, uint32_t carry)
{
    const uint32_t a = af >> 8, s = a - v - carry;
    return (uint16_t)((s & 0xFF) << 8 | GBR_N | ((s & 0xFF) ? 0 : GBR_Z) | ((a & 15) < (v & 15) + carry ? GBR_H : 0) |
                      (a < v + carry ? GBR_C : 0));
}
GBR_INLINE uint16_t gbr_cp(uint16_t af, uint8_t v) { return (uint16_t)((af & 0xFF00) | (gbr_sub(af, v, 0) & 0xFF)); }
GBR_INLINE uint16_t gbr_logic(uint8_t v, uint32_t flags) { return (uint16_t)((uint32_t)v << 8 | (v ? 0 : GBR_Z) | flags); }
GBR_INLINE uint32_t gbr_carry(uint16_t af) { return (af >> 4) & 1; }

GBR_INLINE uint8_t gbr_incf(uint16_t* af, uint8_t v)
{
    v++;
    *af = (uint16_t)((*af & 0xFF10) | (v ? 0 : GBR_Z) | ((v & 15) ? 0 : GBR_H));
    return v;
}
GBR_INLINE uint8_t gbr_decf(uint16_t* af, uint8_t v)
{
    v--;
    *af = (uint16_t)((*af & 0xFF10) | GBR_N | (v ? 0 : GBR_Z) | ((v & 15) == 15 ? GBR_H : 0));
    return v;
}
GBR_INLINE uint16_t gbr_addhl(uint16_t* af, uint16_t hl, uint16_t v)
{
    *af = (uint16_t)((*af & 0xFF80) | (((hl & 0xFFF) + (v & 0xFFF)) > 0xFFF ? GBR_H : 0) |
                     ((uint32_t)hl + v > 0xFFFF ? GBR_C : 0));
    return (uint16_t)(hl + v);
}
/* SP plus a signed byte (add sp,e and ld hl,sp+e): the flags come from the low byte, unsigned */
GBR_INLINE uint16_t gbr_addsp(uint16_t* af, uint16_t sp, uint8_t e)
{
    *af = (uint16_t)((*af & 0xFF00) | ((sp & 15) + (e & 15) > 15 ? GBR_H : 0) | ((sp & 0xFF) + e > 0xFF ? GBR_C : 0));
    return (uint16_t)(sp + (int8_t)e);
}
GBR_INLINE uint16_t gbr_daa(uint16_t af)
{
    uint32_t a = af >> 8, c = af & GBR_C;
    if (af & GBR_N)
    {
        if (af & GBR_H) a -= 6;
        if (c) a -= 0x60;
    }
    else
    {
        const uint32_t old = a;
        if ((af & GBR_H) || (old & 15) > 9) a += 6;
        if (c || old > 0x99) { a += 0x60; c = GBR_C; }
    }
    a &= 0xFF;
    return (uint16_t)(a << 8 | (af & GBR_N) | (a ? 0 : GBR_Z) | c);
}
/* The CB page's rotates and shifts: kind = bits 3-5 of its opcode; returns the value, sets F */
GBR_INLINE uint8_t gbr_shift(uint16_t* af, uint32_t kind, uint8_t v)
{
    const uint32_t cin = gbr_carry(*af);
    uint32_t out = 0, n = 0;
    switch (kind)
    {
    case 0: out = v >> 7; n = (uint32_t)v << 1 | out; break;       /* rlc  */
    case 1: out = v & 1; n = (uint32_t)v >> 1 | out << 7; break;   /* rrc  */
    case 2: out = v >> 7; n = (uint32_t)v << 1 | cin; break;       /* rl   */
    case 3: out = v & 1; n = (uint32_t)v >> 1 | cin << 7; break;   /* rr   */
    case 4: out = v >> 7; n = (uint32_t)v << 1; break;             /* sla  */
    case 5: out = v & 1; n = (uint32_t)v >> 1 | (v & 0x80); break; /* sra  */
    case 6: n = (uint32_t)v << 4 | v >> 4; break;                  /* swap */
    default: out = v & 1; n = (uint32_t)v >> 1; break;             /* srl  */
    }
    n &= 0xFF;
    *af = (uint16_t)((*af & 0xFF00) | (n ? 0 : GBR_Z) | (out ? GBR_C : 0));
    return (uint8_t)n;
}
GBR_INLINE uint16_t gbr_bit(uint16_t af, uint8_t v, uint32_t bit)
{
    return (uint16_t)((af & 0xFF10) | GBR_H | ((v >> bit) & 1 ? 0 : GBR_Z));
}

#define NEXT(pc, op) do { if (__builtin_expect(h->next(c, (pc), (op)), 0)) return; } while (0)
#define IMM(pc, v) h->imm(c, (pc), (v))
#define RD(a) h->rd(c, (uint16_t)(a))
#define WR(a, v) h->wr(c, (uint16_t)(a), (uint8_t)(v))
#define IDLE() h->idle(c)
#define OAM(a) h->oam(c, (uint16_t)(a))

#endif
