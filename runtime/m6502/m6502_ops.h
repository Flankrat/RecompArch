/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What the 6502's instructions compute, and its interrupts. Included by the interpreter that
 * tools/m6502/gen_interp.py makes and by recompiled game code, after the console's bus header.
 *
 * THE BUS HEADER defines (tools/m6502_test/test_bus.h is the smallest example):
 *   M6502_RD(c, addr)        reads a byte
 *   M6502_WR(c, addr, v)     writes one
 *   M6502_KNOWN(c, addr, v)  reads a byte of the program whose value is known already (recompiled code)
 *   M6502_RD_OPCODE, M6502_KNOWN_OPCODE   the same two for an instruction's first byte, if the console wants to
 *                            know which read that is (a European NES does); left out: like the others
 * Each is one cycle: the console moves its picture and sound chips on by one, and at its end sets
 * c->lines to what the interrupt lines are then. c->cycles is the moment the cycle starts; it is
 * counted here afterwards. A console that stops the processor for a while (the NES's memory copies)
 * does so inside M6502_RD or M6502_KNOWN, before the read that counts: for each cycle it puts in it
 * adds 1 to c->cycles, and calls m6502_cycle_begins(c) before the last one, the read itself. */
#ifndef RECOMPARCH_M6502_OPS_H
#define RECOMPARCH_M6502_OPS_H

#include "m6502_state.h"

#ifndef M6502_RD_OPCODE
#define M6502_RD_OPCODE(c, addr) M6502_RD(c, addr)
#endif
#ifndef M6502_KNOWN_OPCODE
#define M6502_KNOWN_OPCODE(c, addr, v) M6502_KNOWN(c, addr, v)
#endif

static inline void m6502_cycle_begins(M6502* c) { c->sample = c->lines; }

static inline uint32_t m6502_rd(M6502* c, uint32_t a)
{
    uint32_t v;
    m6502_cycle_begins(c);
    v = M6502_RD(c, a & 0xFFFF);
    c->cycles++;
    return v;
}
static inline uint32_t m6502_opcode(M6502* c)
{
    uint32_t v;
    m6502_cycle_begins(c);
    v = M6502_RD_OPCODE(c, c->pc);
    c->cycles++;
    return v;
}
static inline void m6502_known_opcode(M6502* c, uint32_t a, uint32_t v)
{
    m6502_cycle_begins(c);
    M6502_KNOWN_OPCODE(c, a, v);
    c->cycles++;
}
static inline void m6502_known(M6502* c, uint32_t a, uint32_t v)
{
    m6502_cycle_begins(c);
    M6502_KNOWN(c, a, v);
    c->cycles++;
}
static inline void m6502_wr(M6502* c, uint32_t a, uint32_t v)
{
    m6502_cycle_begins(c);
    M6502_WR(c, a & 0xFFFF, v & 0xFF);
    c->cycles++;
}
static inline void m6502_push(M6502* c, uint32_t v)
{
    m6502_wr(c, 0x100u | c->s, v);
    c->s--;
}
static inline void m6502_push16(M6502* c, uint32_t v)
{
    m6502_push(c, v >> 8);
    m6502_push(c, v);
}

/* ---- flags ---- */

static inline void m6502_nz(M6502* c, uint32_t v) { c->n = c->z = (uint8_t)v; }
static inline uint32_t m6502_p(const M6502* c) /* N V 1 - D I Z C */
{
    return (c->n & 0x80u) | (uint32_t)c->v << 6 | 0x20u | (uint32_t)c->d << 3 | (uint32_t)c->i << 2 | (c->z ? 0u : 2u) | c->c;
}
static inline void m6502_set_p(M6502* c, uint32_t p)
{
    c->n = (uint8_t)(p & 0x80);
    c->v = (p >> 6) & 1;
    c->d = (p >> 3) & 1;
    c->i = (p >> 2) & 1;
    c->z = (uint8_t)(~p & 2);
    c->c = p & 1;
}
static inline void m6502_adc(M6502* c, uint32_t v) /* SBC adds the value with all bits turned */
{
    uint32_t r = c->a + v + c->c;
    c->v = (uint8_t)(((c->a ^ r) & (v ^ r)) >> 7 & 1);
    c->c = (uint8_t)(r >> 8);
    m6502_nz(c, c->a = (uint8_t)r);
}
static inline void m6502_cmp(M6502* c, uint32_t reg, uint32_t v)
{
    c->c = reg >= v;
    m6502_nz(c, reg - v);
}
static inline void m6502_bit(M6502* c, uint32_t v)
{
    c->n = (uint8_t)v;
    c->v = (v >> 6) & 1;
    c->z = (uint8_t)(c->a & v);
}
static inline uint32_t m6502_shifted(M6502* c, uint32_t r, uint32_t carry)
{
    c->c = (uint8_t)carry;
    m6502_nz(c, r);
    return r & 0xFF;
}
static inline uint32_t m6502_asl(M6502* c, uint32_t v) { return m6502_shifted(c, v << 1, v >> 7); }
static inline uint32_t m6502_rol(M6502* c, uint32_t v) { return m6502_shifted(c, v << 1 | c->c, v >> 7); }
static inline uint32_t m6502_lsr(M6502* c, uint32_t v) { return m6502_shifted(c, v >> 1, v & 1); }
static inline uint32_t m6502_ror(M6502* c, uint32_t v) { return m6502_shifted(c, v >> 1 | (uint32_t)c->c << 7, v & 1); }

/* ---- opcodes the manual leaves out: two things done at once ---- */

static inline void m6502_anc(M6502* c, uint32_t v) /* AND, and N goes into C too */
{
    m6502_nz(c, c->a &= (uint8_t)v);
    c->c = c->a >> 7;
}
static inline void m6502_arr(M6502* c, uint32_t v) /* AND and ROR, but C and V come from bits 6 and 5 */
{
    c->a = (uint8_t)m6502_ror(c, c->a & v);
    c->c = (c->a >> 6) & 1;
    c->v = ((c->a >> 6) ^ (c->a >> 5)) & 1;
}
static inline void m6502_sbx(M6502* c, uint32_t v) /* X = (A AND X) - v, flags as CMP */
{
    uint32_t both = c->a & c->x;
    m6502_cmp(c, both, v);
    c->x = (uint8_t)(both - v);
}
static inline void m6502_jam(M6502* c, uint32_t behind) /* reads on without an end; m6502_step goes on with FFFF */
{
    static const uint16_t at[9] = {0xFFFF, 0xFFFE, 0xFFFE, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF};
    int k;
    (void)m6502_rd(c, behind);
    for (k = 0; k < 9; k++)
        (void)m6502_rd(c, at[k]);
    c->jammed = 1;
    c->interrupt = 0;
}

/* ---- interrupts ---- */

/* In an instruction's last cycle: does an interrupt follow? Decided by what the lines were when
 * this cycle began, and by the I flag before the instruction changes it. */
static inline void m6502_poll(M6502* c)
{
    c->interrupt = c->sample & (M6502_NMI | (c->i ^ 1));
#ifdef M6502_NMI_LIKE_MESENCE
    c->polled_at = c->cycles;
#endif
}
static inline void m6502_poll_again(M6502* c) { c->interrupt |= c->sample & (M6502_NMI | (c->i ^ 1)); }

/* Before a taken branch's third cycle the chip doesn't look, neither for an IRQ nor for an NMI (sources:
 * _branch in tools/m6502/semantics.py). MesenCE does look for an NMI; defining M6502_NMI_LIKE_MESENCE does it
 * its way, so that a comparison with it finds everything else.
 * MesenCE also decides anew when a memory copy stopped the processor in the third cycle (more than one cycle went by
 * since the poll in the second): its copy's cycles keep sampling the lines (NesCpu.cpp EndCpuCycle), so the last of
 * them decides, IRQ included (NesCpu.h BranchRelative's `_runIrq = _prevRunIrq` is overwritten; b21adf2). */
#ifdef M6502_NMI_LIKE_MESENCE
#define M6502_BRANCH_POLL(c) \
    ((c)->cycles - (c)->polled_at > 1 ? (void)((c)->interrupt = (c)->sample & (M6502_NMI | ((c)->i ^ 1))) \
                                       : (void)((c)->interrupt |= (c)->sample & M6502_NMI))
#else
#define M6502_BRANCH_POLL(c) ((void)0)
#endif

/* The part BRK, IRQ and NMI share: five cycles. p: 30 or 20 (bit 4 tells BRK from the others).
 * Which way it goes is decided only now: an NMI that came meanwhile takes over from the others.
 * Nobody asks for interrupts here, so at least one instruction of the handler runs. */
static inline void m6502_enter(M6502* c, uint32_t return_to, uint32_t p)
{
    uint32_t at = 0xFFFE, lo;
    m6502_push16(c, return_to);
    m6502_push(c, m6502_p(c) | p);
    if (c->sample & M6502_NMI)
    {
        at = 0xFFFA;
        c->lines &= (uint8_t)~M6502_NMI;
    }
    lo = m6502_rd(c, at);
    c->i = 1;
    c->pc = (uint16_t)(lo | m6502_rd(c, at + 1) << 8);
    c->interrupt = 0;
}

void m6502_reset(M6502* c); /* the reset button: registers stay, 7 cycles */
void m6502_power(M6502* c); /* switched on */

#ifdef M6502_IMPLEMENT /* defined in one file per console: the interpreter's */

void m6502_reset(M6502* c)
{
    int k;
    uint32_t lo;
    c->jammed = c->interrupt = 0;
    c->lines &= (uint8_t)~M6502_NMI;
    (void)m6502_rd(c, c->pc);
    (void)m6502_rd(c, c->pc);
    for (k = 0; k < 3; k++) /* as an interrupt, but nothing is written */
        (void)m6502_rd(c, 0x100u | c->s--);
    lo = m6502_rd(c, 0xFFFC);
    c->i = 1;
    c->pc = (uint16_t)(lo | m6502_rd(c, 0xFFFD) << 8);
}

void m6502_power(M6502* c)
{
    c->a = c->x = c->y = c->s = 0; /* s is FD behind the reset */
    c->pc = 0;
    c->lines = 0;
    m6502_set_p(c, 0);
    m6502_reset(c);
}

#endif /* M6502_IMPLEMENT */
#endif
