/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What the HuC6280's instructions compute, and its interrupts. Included by the interpreter that
 * tools/huc6280/gen_interp.py makes and by recompiled game code, after the console's bus header.
 * The order of cycles and the flags follow MesenCE b21adf2, Core/PCE/PceCpu*.cpp (Copyright (C) 2014-2026 Sour, 2026
 * contributors, GPL-3.0-or-later). Rewritten for RecompArch.
 *
 * THE BUS HEADER defines (runtime/retro_mesen/pce_code.h does it for game code):
 *   HUC6280_RD(c, addr)          reads a byte
 *   HUC6280_WR(c, addr, v)       writes one
 *   HUC6280_IDLE(c, n)           n cycles without either
 *   HUC6280_KNOWN(c, addr, n)    reads n bytes of the program one after the other whose values are known already
 *                                (recompiled code)
 *   HUC6280_VDC(c, reg, v)       ST0, ST1, ST2: writes to the picture chip, whatever the memory map says
 *   HUC6280_SPEED(c, fast)       CSH, CSL: how long a cycle is from now on; takes no time itself
 *   HUC6280_TAM(c, which, v), HUC6280_TMA(c, which)   the memory map; take no time themselves
 *   HUC6280_LINES(c)             who asks for an interrupt and may, at this moment (only for huc6280_interrupt)
 * In each cycle the console moves its other chips on, THEN notes in c->interrupt who asks for an interrupt (0 while c->i
 * is set) and counts c->cycles, THEN does the access. */
#ifndef RECOMPARCH_HUC6280_OPS_H
#define RECOMPARCH_HUC6280_OPS_H

#include "huc6280_state.h"

enum
{
    HUC6280_VECTOR_IRQ2 = 0xFFF6,
    HUC6280_VECTOR_IRQ1 = 0xFFF8,
    HUC6280_VECTOR_TIMER = 0xFFFA,
    HUC6280_VECTOR_RESET = 0xFFFE
};

static inline uint32_t huc6280_rd(Huc6280* c, uint32_t a) { return HUC6280_RD(c, a); }
static inline void huc6280_wr(Huc6280* c, uint32_t a, uint32_t v) { HUC6280_WR(c, a, v & 0xFF); }
static inline void huc6280_idle(Huc6280* c, uint32_t n) { HUC6280_IDLE(c, n); }
static inline void huc6280_vdc(Huc6280* c, uint32_t reg, uint32_t v) { HUC6280_VDC(c, reg, v); }

static inline void huc6280_push(Huc6280* c, uint32_t v)
{
    huc6280_wr(c, 0x2100u | c->s, v);
    c->s--;
}
static inline uint32_t huc6280_pull(Huc6280* c)
{
    c->s++;
    return huc6280_rd(c, 0x2100u | c->s);
}
static inline void huc6280_push16(Huc6280* c, uint32_t v)
{
    huc6280_push(c, v >> 8);
    huc6280_push(c, v);
}

/* ---- flags ---- */

static inline void huc6280_nz(Huc6280* c, uint32_t v) { c->n = c->z = (uint8_t)v; }
static inline uint32_t huc6280_p(const Huc6280* c) /* N V T - D I Z C; the bit in the middle tells BRK from the others */
{
    return (c->n & 0x80u) | (uint32_t)c->v << 6 | (uint32_t)c->t << 5 | (uint32_t)c->d << 3 | (uint32_t)c->i << 2 | (c->z ? 0u : 2u) | c->c;
}
static inline void huc6280_set_p(Huc6280* c, uint32_t p)
{
    c->n = (uint8_t)(p & 0x80);
    c->v = (p >> 6) & 1;
    c->t = (p >> 5) & 1;
    c->d = (p >> 3) & 1;
    c->i = (p >> 2) & 1;
    c->z = (uint8_t)(~p & 2);
    c->c = p & 1;
}
/* With decimal numbers V stays as it was, and N and Z belong to the decimal result. */
static inline uint32_t huc6280_adc(Huc6280* c, uint32_t s, uint32_t v)
{
    uint32_t r = s + v + c->c;
    if (c->d)
    {
        if ((s & 15) + (v & 15) + c->c > 9)
            r += 6;
        if (r > 0x9F)
            r += 0x60;
    }
    else
        c->v = (uint8_t)(((s ^ r) & (v ^ r)) >> 7 & 1);
    c->c = r > 0xFF;
    huc6280_nz(c, r);
    return r & 0xFF;
}
static inline void huc6280_sbc(Huc6280* c, uint32_t v)
{
    const uint32_t w = v ^ 0xFFu, r = c->a + w + c->c, low = (c->a & 15u) + (w & 15u) + c->c;
    uint32_t to = r;
    if (c->d)
        to -= (r > 0xFF ? 0u : 0x60u) + (low > 15 ? 0u : 6u);
    else
        c->v = (uint8_t)(((c->a ^ r) & (w ^ r)) >> 7 & 1);
    c->c = r > 0xFF;
    huc6280_nz(c, c->a = (uint8_t)to);
}
static inline void huc6280_cmp(Huc6280* c, uint32_t reg, uint32_t v)
{
    c->c = reg >= v;
    huc6280_nz(c, reg - v);
}
static inline void huc6280_test(Huc6280* c, uint32_t v, uint32_t mask) /* BIT, TST: N and V are the value's own bits */
{
    c->n = (uint8_t)v;
    c->v = (v >> 6) & 1;
    c->z = (uint8_t)(v & mask);
}
static inline uint32_t huc6280_shifted(Huc6280* c, uint32_t r, uint32_t carry)
{
    c->c = (uint8_t)carry;
    huc6280_nz(c, r);
    return r & 0xFF;
}
static inline uint32_t huc6280_asl(Huc6280* c, uint32_t v) { return huc6280_shifted(c, v << 1, v >> 7); }
static inline uint32_t huc6280_rol(Huc6280* c, uint32_t v) { return huc6280_shifted(c, v << 1 | c->c, v >> 7); }
static inline uint32_t huc6280_lsr(Huc6280* c, uint32_t v) { return huc6280_shifted(c, v >> 1, v & 1); }
static inline uint32_t huc6280_ror(Huc6280* c, uint32_t v) { return huc6280_shifted(c, v >> 1 | (uint32_t)c->c << 7, v & 1); }

/* ---- block copies ---- */

/* The copy itself and the end of the instruction; Y, A and X are on the stack meanwhile. source_step, target_step: added
 * after each byte; *_turns: every second time it is taken away again (TIA, TAI). A length of 0 means 65,536 bytes. No
 * interrupt gets in between. */
static inline void huc6280_copy(Huc6280* c, uint32_t source, uint32_t target, uint32_t length, int source_step, int source_turns,
                                int target_step, int target_turns)
{
    uint32_t count = 0;
    huc6280_idle(c, 1);
    do
    {
        const int back = (count & 1) != 0;
        uint32_t v;
        huc6280_idle(c, 1);
        v = huc6280_rd(c, source);
        huc6280_idle(c, 1);
        huc6280_wr(c, target, v);
        huc6280_idle(c, 2);
        source = (source + (uint32_t)(source_turns && back ? -source_step : source_step)) & 0xFFFF;
        target = (target + (uint32_t)(target_turns && back ? -target_step : target_step)) & 0xFFFF;
        count++;
    } while (((length - count) & 0xFFFF) != 0);
    huc6280_idle(c, 1);
    c->x = (uint8_t)huc6280_pull(c);
    c->a = (uint8_t)huc6280_pull(c);
    c->y = (uint8_t)huc6280_pull(c);
}

/* ---- interrupts ---- */

/* The part BRK and the others share. brk: 10 for BRK. */
static inline void huc6280_enter(Huc6280* c, uint32_t return_to, uint32_t brk, uint32_t vector)
{
    uint32_t lo;
    huc6280_push16(c, return_to);
    huc6280_push(c, huc6280_p(c) | brk);
    c->d = c->t = 0;
    c->i = 1;
    lo = huc6280_rd(c, vector);
    c->pc = (uint16_t)(lo | huc6280_rd(c, vector + 1) << 8);
    huc6280_idle(c, 1);
}

#ifdef HUC6280_LINES /* the console's own file: the interpreter's */

/* Behind an instruction with c->interrupt set. The timer must still ask now (a program that has just answered it is left
 * alone); for the picture chip it counts that it asked in the instruction's last cycle. Games need both, see MesenCE's
 * PceCpu::ProcessIrq (b21adf2). */
static inline void huc6280_interrupt(Huc6280* c)
{
    const uint32_t asked = c->interrupt;
    uint32_t vector;
    if (asked & HUC6280_LINES(c) & HUC6280_TIMER)
        vector = HUC6280_VECTOR_TIMER;
    else if (asked & HUC6280_IRQ1)
        vector = HUC6280_VECTOR_IRQ1;
    else if (asked & HUC6280_IRQ2)
        vector = HUC6280_VECTOR_IRQ2;
    else
    {
        c->interrupt = 0;
        return;
    }
    (void)huc6280_rd(c, c->pc); /* the opcode it doesn't get to run, twice */
    (void)huc6280_rd(c, c->pc);
    huc6280_enter(c, c->pc, 0, vector);
}

#endif
#endif
