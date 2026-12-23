/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What the 65816's instructions compute, and its interrupts. Included by the interpreter that
 * tools/w65816/gen_interp.py makes and by recompiled game code, after the console's bus header.
 *
 * THE BUS HEADER defines (tools/w65816_test/test_bus.h is the smallest example):
 *   W65816_RD(c, addr)            a byte from a 24-bit address
 *   W65816_RD_TIME(c, addr, v)    a byte of the program whose value v is known already (recompiled code)
 *   W65816_WR(c, addr, v)         a byte
 *   W65816_IDLE(c)                a cycle without a bus access
 *   W65816_COST(c, addr)          how long an access to this address takes, in the unit of c->cycles, and
 *   W65816_COST_IDLE              how long a cycle without one takes (SNES: 6, 8 or 12 clocks; and 6)
 *   W65816_SYNC(c)                (may be left out) called before the processor looks at irq_line and nmi_pending:
 *                                 the console brings them up to c->cycles
 * Each is called when c->cycles is the moment the cycle starts; its cost is added here afterwards. */
#ifndef RECOMPARCH_W65816_OPS_H
#define RECOMPARCH_W65816_OPS_H

#include "w65816_state.h"

#ifndef W65816_SYNC
#define W65816_SYNC(c) ((void)(c))
#endif

/* ---- one cycle each ---- */

static inline uint32_t w65816_rd(W65816* c, uint32_t a)
{
    const uint32_t v = W65816_RD(c, a);
    c->cycles += W65816_COST(c, a);
    return v;
}
static inline void w65816_rd_time(W65816* c, uint32_t a, uint32_t v)
{
    W65816_RD_TIME(c, a, v);
    (void)v;
    c->cycles += W65816_COST(c, a);
}
static inline void w65816_wr(W65816* c, uint32_t a, uint32_t v)
{
    W65816_WR(c, a, v & 0xFF);
    c->cycles += W65816_COST(c, a);
}
static inline void w65816_idle(W65816* c)
{
    W65816_IDLE(c);
    c->cycles += W65816_COST_IDLE;
}
/* The stack. In emulation it stays in page 1 for the instructions the 6502 had (_old). */
static inline void w65816_push(W65816* c, uint32_t v)
{
    w65816_wr(c, c->s, v);
    c->s--;
}
static inline uint32_t w65816_pull(W65816* c)
{
    c->s++;
    return w65816_rd(c, c->s);
}
static inline void w65816_push_old(W65816* c, uint32_t v)
{
    w65816_wr(c, c->s, v);
    c->s = (uint16_t)(0x100 | ((c->s - 1) & 0xFF));
}
static inline uint32_t w65816_pull_old(W65816* c)
{
    c->s = (uint16_t)(0x100 | ((c->s + 1) & 0xFF));
    return w65816_rd(c, c->s);
}

/* Is there an interrupt to take behind this instruction? Asked at the beginning of its last cycle, with
 * the I flag as it is then: so CLI, SEI and PLP, which change it in that very cycle, work one instruction late. */
static inline void w65816_poll(W65816* c)
{
    W65816_SYNC(c);
    c->take = c->nmi_pending || (c->irq_line && !c->i);
}

/* The second and last cycle of an instruction without an operand (NOP, INX, TAX, ASL A and so on). If an interrupt was
 * seen, the processor reads the next instruction's first byte for nothing instead of pausing, which can take longer
 * (SNES: 8 clocks in a slow cartridge, not 6). bsnes (idleIRQ) and MesenCE (IdleOrRead) do the same. */
static inline void w65816_idle_or_read(W65816* c, uint32_t next_pc)
{
    if (c->take)
        w65816_rd(c, (uint32_t)c->pb << 16 | next_pc);
    else
        w65816_idle(c);
}

/* ---- the status register ---- */

static inline uint32_t w65816_get_p(const W65816* c)
{
    return (uint32_t)(c->n << 7 | c->v << 6 | c->m8 << 5 | c->x8 << 4 | c->dec << 3 | c->i << 2 | c->z << 1 | c->c);
}
static inline void w65816_narrow(W65816* c) /* after M, X or E have changed */
{
    if (c->e)
    {
        c->m8 = c->x8 = 1;
        c->s = (uint16_t)(0x100 | (c->s & 0xFF));
    }
    if (c->x8)
        c->x &= 0xFF, c->y &= 0xFF;
}
static inline void w65816_set_p(W65816* c, uint32_t v)
{
    c->n = v >> 7 & 1, c->v = v >> 6 & 1, c->m8 = v >> 5 & 1, c->x8 = v >> 4 & 1;
    c->dec = v >> 3 & 1, c->i = v >> 2 & 1, c->z = v >> 1 & 1, c->c = v & 1;
    w65816_narrow(c);
}
static inline void w65816_xce(W65816* c)
{
    const uint8_t e = c->e;
    c->e = c->c;
    c->c = e;
    w65816_narrow(c);
}

/* ---- arithmetic on 8 or 16 bits ---- */

static inline uint32_t w65816_nz(W65816* c, uint32_t v, uint32_t bits)
{
    v &= (1u << bits) - 1;
    c->n = (uint8_t)(v >> (bits - 1));
    c->z = v == 0;
    return v;
}
/* x + y + C. For x - y - (1 - C) y comes in with its bits turned round, subtract is 1 and only the correction
 * of decimal digits differs: a digit that made a carry gets 6 more when adding, one that made none 6 less when
 * subtracting. V is taken before the uppermost digit's correction. */
static inline uint32_t w65816_sum(W65816* c, uint32_t x, uint32_t y, uint32_t bits, uint32_t subtract)
{
    uint32_t r;
    if (!c->dec)
    {
        r = x + y + c->c;
        c->v = (uint8_t)((~(x ^ y) & (x ^ r)) >> (bits - 1) & 1);
        c->c = (uint8_t)(r >> bits);
    }
    else
    {
        uint32_t carry = c->c, at;
        r = 0;
        for (at = 0; at < bits; at += 4)
        {
            uint32_t digit = (x >> at & 15) + (y >> at & 15) + carry;
            if (at == bits - 4)
                c->v = (uint8_t)((~(x ^ y) & (x ^ digit << at)) >> (bits - 1) & 1);
            if (!subtract && digit > 9)
                digit += 6;
            carry = digit > 15;
            if (subtract && !carry)
                digit -= 6;
            r |= (digit & 15) << at;
        }
        c->c = (uint8_t)carry;
    }
    return w65816_nz(c, r, bits);
}
static inline uint32_t w65816_adc(W65816* c, uint32_t x, uint32_t y, uint32_t bits) { return w65816_sum(c, x, y, bits, 0); }
static inline uint32_t w65816_sbc(W65816* c, uint32_t x, uint32_t y, uint32_t bits)
{
    return w65816_sum(c, x, y ^ ((1u << bits) - 1), bits, 1);
}
static inline void w65816_cmp(W65816* c, uint32_t x, uint32_t y, uint32_t bits)
{
    c->c = x >= y;
    w65816_nz(c, x - y, bits);
}
static inline void w65816_bit(W65816* c, uint32_t x, uint32_t y, uint32_t bits)
{
    c->n = y >> (bits - 1) & 1;
    c->v = y >> (bits - 2) & 1;
    c->z = (x & y) == 0;
}
static inline uint32_t w65816_asl(W65816* c, uint32_t v, uint32_t bits)
{
    c->c = v >> (bits - 1) & 1;
    return w65816_nz(c, v << 1, bits);
}
static inline uint32_t w65816_rol(W65816* c, uint32_t v, uint32_t bits)
{
    const uint32_t in = c->c;
    c->c = v >> (bits - 1) & 1;
    return w65816_nz(c, v << 1 | in, bits);
}
static inline uint32_t w65816_lsr(W65816* c, uint32_t v, uint32_t bits)
{
    c->c = v & 1;
    return w65816_nz(c, v >> 1, bits);
}
static inline uint32_t w65816_ror(W65816* c, uint32_t v, uint32_t bits)
{
    const uint32_t in = c->c;
    c->c = v & 1;
    return w65816_nz(c, v >> 1 | in << (bits - 1), bits);
}
static inline uint32_t w65816_inc(W65816* c, uint32_t v, uint32_t bits) { return w65816_nz(c, v + 1, bits); }
static inline uint32_t w65816_dec(W65816* c, uint32_t v, uint32_t bits) { return w65816_nz(c, v - 1, bits); }
static inline uint32_t w65816_tsb(W65816* c, uint32_t v, uint32_t bits)
{
    const uint32_t a = c->a & ((1u << bits) - 1);
    c->z = (a & v) == 0;
    return v | a;
}
static inline uint32_t w65816_trb(W65816* c, uint32_t v, uint32_t bits)
{
    const uint32_t a = c->a & ((1u << bits) - 1);
    c->z = (a & v) == 0;
    return v & ~a;
}

/* ---- interrupts ---- */

int w65816_interrupt(W65816* c); /* takes the one that was seen (take), if any; 1: it did */
int w65816_asleep(W65816* c);    /* 1: WAI or STP; the time has been spent */
void w65816_reset(W65816* c);    /* the state behind a reset; c->pc is read from 00FFFC, two cycles */

#ifdef W65816_IMPLEMENT /* defined in one file per console: the interpreter's */

int w65816_interrupt(W65816* c)
{
    uint32_t vector, to;
    if (!c->take)
        return 0;
    vector = c->nmi_pending ? (c->e ? 0xFFFAu : 0xFFEAu) : (c->e ? 0xFFFEu : 0xFFEEu);
    c->nmi_pending = 0;
    w65816_rd(c, (uint32_t)c->pb << 16 | c->pc); /* the next instruction's first byte: read for nothing */
    w65816_idle(c);
    if (c->e)
    {
        w65816_push_old(c, c->pc >> 8);
        w65816_push_old(c, c->pc);
        w65816_push_old(c, w65816_get_p(c) & ~0x10u); /* the bit that tells an IRQ from a BRK */
    }
    else
    {
        w65816_push(c, c->pb);
        w65816_push(c, c->pc >> 8);
        w65816_push(c, c->pc);
        w65816_push(c, w65816_get_p(c));
    }
    c->i = 1;
    c->dec = 0;
    c->pb = 0;
    to = w65816_rd(c, vector);
    w65816_poll(c);
    to |= w65816_rd(c, vector + 1) << 8;
    c->pc = (uint16_t)to;
    return 1;
}

int w65816_asleep(W65816* c)
{
    if (c->stopped)
    {
        w65816_idle(c);
        return 1;
    }
    if (!c->waiting)
        return 0;
    /* Each cycle looks before it begins. The one that sees an interrupt is followed by one more: bsnes and MesenCE do the
     * same (WAI in wdc65816/instructions-other.cpp, SnesCpu::ProcessHaltedState). The I flag doesn't matter: with it set WAI only waits. */
    if (c->waiting == 2)
        c->waiting = 0, w65816_poll(c);
    else
    {
        W65816_SYNC(c);
        if (c->nmi_pending || c->irq_line)
            c->waiting = 2;
    }
    w65816_idle(c);
    return 1;
}

void w65816_reset(W65816* c)
{
    c->e = c->i = c->m8 = c->x8 = 1;
    c->dec = 0;
    c->d = 0;
    c->db = c->pb = 0;
    c->s = (uint16_t)(0x100 | (c->s & 0xFF));
    c->x &= 0xFF, c->y &= 0xFF;
    c->waiting = c->stopped = c->nmi_pending = c->take = c->code_changed = 0;
    c->pc = (uint16_t)w65816_rd(c, 0xFFFC);
    c->pc = (uint16_t)(c->pc | w65816_rd(c, 0xFFFD) << 8);
}

#endif /* W65816_IMPLEMENT */
#endif
