/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What the SPC700's instructions compute. Included by the interpreter that tools/spc700/gen_interp.py
 * makes and by recompiled code, after the console's bus header.
 *
 * THE BUS HEADER defines (tools/spc700_test/test_bus.h is the smallest example):
 *   SPC700_RD(c, addr)        a byte (1 cycle). Many instructions read where they are about to write, or
 *                             the byte behind them, and throw the value away: those come here too,
 *                             because reading some of the console's registers changes them
 *   SPC700_RD_TIME(c, addr)   a byte of the program whose value is known already or not wanted
 *   SPC700_WR(c, addr, v)     a byte (1 cycle)
 *   SPC700_IDLE(c, n)         n cycles without a bus access
 * Each is called when c->cycles is the moment the access starts; its cycle is added here afterwards.
 * A bus that makes the processor wait adds the wait to c->cycles itself.
 *
 * There are no interrupts: the SNES connects none, and nothing here pretends to know their timing. */
#ifndef RECOMPARCH_SPC700_OPS_H
#define RECOMPARCH_SPC700_OPS_H

#include "spc700_state.h"

static inline uint32_t spc700_rd(Spc700* c, uint32_t a)
{
    uint32_t v = SPC700_RD(c, a & 0xFFFF);
    c->cycles++;
    return v;
}
static inline void spc700_rd_time(Spc700* c, uint32_t a)
{
    SPC700_RD_TIME(c, a & 0xFFFF);
    c->cycles++;
}
static inline void spc700_wr(Spc700* c, uint32_t a, uint32_t v)
{
    SPC700_WR(c, a & 0xFFFF, v & 0xFF);
    c->cycles++;
}
static inline void spc700_idle(Spc700* c, uint32_t n)
{
    SPC700_IDLE(c, n);
    c->cycles += n;
}
static inline void spc700_push(Spc700* c, uint32_t v)
{
    spc700_wr(c, 0x100u | c->sp, v);
    c->sp--;
}
static inline uint32_t spc700_pop(Spc700* c)
{
    c->sp++;
    return spc700_rd(c, 0x100u | c->sp);
}

/* ---- PSW ---- */

static inline uint32_t spc700_get_psw(const Spc700* c)
{
    return (uint32_t)(c->n << 7 | c->v << 6 | (c->page >> 8) << 5 | c->b << 4 | c->h << 3 | c->i << 2 | c->z << 1 | c->c);
}
static inline void spc700_set_psw(Spc700* c, uint32_t v)
{
    c->n = v >> 7 & 1, c->v = v >> 6 & 1, c->page = (uint16_t)((v >> 5 & 1) << 8), c->b = v >> 4 & 1;
    c->h = v >> 3 & 1, c->i = v >> 2 & 1, c->z = v >> 1 & 1, c->c = v & 1;
}
static inline uint32_t spc700_nz(Spc700* c, uint32_t v) /* N and Z from a byte */
{
    c->n = v >> 7 & 1;
    c->z = (v & 0xFF) == 0;
    return v & 0xFF;
}

/* ---- arithmetic ---- */

static inline uint32_t spc700_or(Spc700* c, uint32_t x, uint32_t y) { return spc700_nz(c, x | y); }
static inline uint32_t spc700_and(Spc700* c, uint32_t x, uint32_t y) { return spc700_nz(c, x & y); }
static inline uint32_t spc700_eor(Spc700* c, uint32_t x, uint32_t y) { return spc700_nz(c, x ^ y); }
static inline uint32_t spc700_adc(Spc700* c, uint32_t x, uint32_t y)
{
    const uint32_t r = x + y + c->c, into = x ^ y ^ r; /* `into`: the carry into every bit */
    c->h = into >> 4 & 1;
    c->v = (into >> 7 ^ into >> 8) & 1;
    c->c = into >> 8 & 1;
    return spc700_nz(c, r);
}
static inline uint32_t spc700_sbc(Spc700* c, uint32_t x, uint32_t y) { return spc700_adc(c, x, y ^ 0xFF); }
static inline void spc700_cmp(Spc700* c, uint32_t x, uint32_t y)
{
    c->c = x >= y;
    spc700_nz(c, x - y);
}

/* YA with a word; H and V belong to the upper byte's half of the sum */
static inline uint32_t spc700_addw(Spc700* c, uint32_t x, uint32_t y)
{
    uint32_t lo, hi;
    c->c = 0;
    lo = spc700_adc(c, x & 0xFF, y & 0xFF);
    hi = spc700_adc(c, x >> 8, y >> 8);
    c->z = (lo | hi) == 0;
    return hi << 8 | lo;
}
static inline uint32_t spc700_subw(Spc700* c, uint32_t x, uint32_t y)
{
    uint32_t lo, hi;
    c->c = 1;
    lo = spc700_sbc(c, x & 0xFF, y & 0xFF);
    hi = spc700_sbc(c, x >> 8, y >> 8);
    c->z = (lo | hi) == 0;
    return hi << 8 | lo;
}
static inline void spc700_nz16(Spc700* c, uint32_t v)
{
    c->n = v >> 15 & 1;
    c->z = (v & 0xFFFF) == 0;
}

static inline uint32_t spc700_asl(Spc700* c, uint32_t v)
{
    c->c = v >> 7 & 1;
    return spc700_nz(c, v << 1);
}
static inline uint32_t spc700_rol(Spc700* c, uint32_t v)
{
    const uint32_t in = c->c;
    c->c = v >> 7 & 1;
    return spc700_nz(c, v << 1 | in);
}
static inline uint32_t spc700_lsr(Spc700* c, uint32_t v)
{
    c->c = v & 1;
    return spc700_nz(c, v >> 1);
}
static inline uint32_t spc700_ror(Spc700* c, uint32_t v)
{
    const uint32_t in = c->c;
    c->c = v & 1;
    return spc700_nz(c, v >> 1 | in << 7);
}
static inline uint32_t spc700_dec(Spc700* c, uint32_t v) { return spc700_nz(c, v - 1); }
static inline uint32_t spc700_inc(Spc700* c, uint32_t v) { return spc700_nz(c, v + 1); }

static inline void spc700_daa(Spc700* c)
{
    uint32_t a = c->a;
    if (c->c || a > 0x99)
        a += 0x60, c->c = 1;
    if (c->h || (a & 15) > 9)
        a += 6;
    c->a = (uint8_t)spc700_nz(c, a);
}
static inline void spc700_das(Spc700* c)
{
    uint32_t a = c->a;
    if (!c->c || a > 0x99)
        a -= 0x60, c->c = 0;
    if (!c->h || (a & 15) > 9)
        a -= 6;
    c->a = (uint8_t)spc700_nz(c, a);
}
static inline void spc700_mul(Spc700* c)
{
    const uint32_t r = (uint32_t)c->y * c->a;
    c->a = (uint8_t)r;
    c->y = (uint8_t)spc700_nz(c, r >> 8); /* N and Z look at Y only */
}
/* YA / X. The chip makes nine quotient bits by shifting and subtracting in 17 bits; the ninth is V. When the
 * quotient doesn't fit, those bits are what is left over, and programs can see it. H compares the
 * low halves of Y and X. The steps are those anomie described in his notes on the SPC700. */
static inline void spc700_div(Spc700* c)
{
    const uint32_t divisor = (uint32_t)c->x << 9;
    uint32_t rest = (uint32_t)c->y << 8 | c->a;
    int bit;
    c->h = (c->y & 15) >= (c->x & 15);
    for (bit = 0; bit < 9; bit++)
    {
        uint32_t quotient_bit;
        rest = (rest << 1 | rest >> 16) & 0x1FFFF; /* the bit that falls out comes back in below */
        quotient_bit = (rest & 1) ^ (rest >= divisor);
        rest = (rest & ~1u) | quotient_bit;
        if (quotient_bit)
            rest = (rest - divisor) & 0x1FFFF;
    }
    c->a = (uint8_t)spc700_nz(c, rest);
    c->v = rest >> 8 & 1;
    c->y = (uint8_t)(rest >> 9);
}

/* A defined beginning. The registers' contents after a reset aren't documented (a program sets them first);
 * pc is the console's to read, from FFFE. */
static inline void spc700_reset(Spc700* c)
{
    c->a = c->x = c->y = c->sp = 0;
    spc700_set_psw(c, 0);
    c->stopped = c->code_changed = 0;
}

#endif
