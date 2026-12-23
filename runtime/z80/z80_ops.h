/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What the Z80's instructions compute, and its interrupts. Included by the interpreter that
 * tools/z80/gen_interp.py makes and by recompiled game code, after the console's bus header.
 *
 * THE BUS HEADER defines (tools/z80_test/test_bus.h is the smallest example):
 *   Z80_FETCH(c, addr)        an opcode byte (4 cycles; the refresh that follows is counted in r)
 *   Z80_FETCH_TIME(c, addr)   the same when its value is known already (recompiled code)
 *   Z80_PEEK(c, addr)         the byte there, without a bus access (is a DD or FD prefix used?)
 *   Z80_RD(c, addr)           a byte (3 cycles)         Z80_RD_TIME(c, addr)  as above
 *   Z80_WR(c, addr, v)        a byte (3 cycles)
 *   Z80_IN(c, port)           Z80_OUT(c, port, v)       16-bit port address (4 cycles)
 *   Z80_IDLE(c, n)            n cycles inside an instruction without a bus access
 *   Z80_INT_VECTOR(c)         the byte on the bus when an interrupt is taken (mode 0: an RST
 *                             opcode, mode 2: the table's low byte); 0xFF where nothing drives it
 * Each is called when c->cycles is the moment the access starts; its cycles are added here
 * afterwards. A bus that makes the processor wait adds the wait to c->cycles itself. */
#ifndef RECOMPARCH_Z80_OPS_H
#define RECOMPARCH_Z80_OPS_H

#include "z80_state.h"

#define Z80_PAIR(hi, lo) ((uint32_t)(hi) << 8 | (lo))

static inline uint32_t z80_count_fetch(Z80* c, uint32_t v)
{
    c->cycles += 4;
    c->r = (uint8_t)((c->r & 0x80) | ((c->r + 1) & 0x7F));
    return v;
}
static inline uint32_t z80_fetch(Z80* c, uint32_t a) { return z80_count_fetch(c, Z80_FETCH(c, a & 0xFFFF)); }
static inline void z80_fetch_time(Z80* c, uint32_t a)
{
    Z80_FETCH_TIME(c, a);
    z80_count_fetch(c, 0);
}
static inline uint32_t z80_rd(Z80* c, uint32_t a)
{
    uint32_t v = Z80_RD(c, a & 0xFFFF);
    c->cycles += 3;
    return v;
}
static inline void z80_rd_time(Z80* c, uint32_t a)
{
    Z80_RD_TIME(c, a);
    c->cycles += 3;
}
static inline void z80_wr(Z80* c, uint32_t a, uint32_t v)
{
    Z80_WR(c, a & 0xFFFF, v & 0xFF);
    c->cycles += 3;
}
static inline uint32_t z80_in(Z80* c, uint32_t port)
{
    uint32_t v = Z80_IN(c, port & 0xFFFF);
    c->cycles += 4;
    return v;
}
static inline void z80_out(Z80* c, uint32_t port, uint32_t v)
{
    Z80_OUT(c, port & 0xFFFF, v & 0xFF);
    c->cycles += 4;
}
static inline void z80_idle(Z80* c, uint32_t n)
{
    Z80_IDLE(c, n);
    c->cycles += n;
}
static inline void z80_push(Z80* c, uint32_t v)
{
    c->sp--;
    z80_wr(c, c->sp, v >> 8);
    c->sp--;
    z80_wr(c, c->sp, v);
}
static inline uint32_t z80_pop(Z80* c)
{
    uint32_t v = z80_rd(c, c->sp);
    c->sp++;
    v |= z80_rd(c, c->sp) << 8;
    c->sp++;
    return v;
}

/* ---- flags ---- */

static inline uint32_t z80_parity(uint32_t v) /* Z80_P if the number of ones in the byte is even */
{
    v ^= v >> 4;
    v ^= v >> 2;
    v ^= v >> 1;
    return (~v & 1) << 2;
}
static inline uint32_t z80_sz(uint32_t v) { return (v & 0xA8) | ((v & 0xFF) == 0 ? Z80_Z : 0u); } /* S Z Y X */
static inline void z80_flags(Z80* c, uint32_t f) { c->f = c->q = (uint8_t)f; }

static inline uint32_t z80_add8(Z80* c, uint32_t x, uint32_t y, uint32_t carry)
{
    uint32_t r = x + y + carry;
    z80_flags(c, z80_sz(r) | ((x ^ y ^ r) & Z80_H) | ((((x ^ r) & (y ^ r)) >> 5) & Z80_P) | (r >> 8));
    return r & 0xFF;
}
static inline uint32_t z80_sub8(Z80* c, uint32_t x, uint32_t y, uint32_t carry)
{
    uint32_t r = x - y - carry;
    z80_flags(c, z80_sz(r) | ((x ^ y ^ r) & Z80_H) | ((((x ^ y) & (x ^ r)) >> 5) & Z80_P) | Z80_N | ((r >> 8) & 1));
    return r & 0xFF;
}
static inline void z80_cp(Z80* c, uint32_t x, uint32_t y) /* Y and X come from the operand here */
{
    z80_sub8(c, x, y, 0);
    z80_flags(c, (c->f & ~0x28u) | (y & 0x28));
}
static inline uint32_t z80_logic(Z80* c, uint32_t r, uint32_t h)
{
    z80_flags(c, z80_sz(r) | z80_parity(r) | h);
    return r;
}
static inline uint32_t z80_inc8(Z80* c, uint32_t v)
{
    uint32_t r = (v + 1) & 0xFF;
    z80_flags(c, z80_sz(r) | ((r & 15) == 0 ? Z80_H : 0u) | (r == 0x80 ? Z80_P : 0u) | (c->f & Z80_C));
    return r;
}
static inline uint32_t z80_dec8(Z80* c, uint32_t v)
{
    uint32_t r = (v - 1) & 0xFF;
    z80_flags(c, z80_sz(r) | ((r & 15) == 15 ? Z80_H : 0u) | (r == 0x7F ? Z80_P : 0u) | Z80_N | (c->f & Z80_C));
    return r;
}
static inline uint32_t z80_add16(Z80* c, uint32_t x, uint32_t y)
{
    uint32_t r = x + y;
    c->wz = (uint16_t)(x + 1);
    z80_flags(c, (c->f & (Z80_S | Z80_Z | Z80_P)) | ((r >> 8) & 0x28) | (((x ^ y ^ r) >> 8) & Z80_H) | (r >> 16));
    return r & 0xFFFF;
}
static inline uint32_t z80_adc16(Z80* c, uint32_t x, uint32_t y)
{
    uint32_t r = x + y + (c->f & 1);
    c->wz = (uint16_t)(x + 1);
    z80_flags(c, ((r >> 8) & 0xA8) | ((r & 0xFFFF) == 0 ? Z80_Z : 0u) | (((x ^ y ^ r) >> 8) & Z80_H) |
                     ((((x ^ r) & (y ^ r)) >> 13) & Z80_P) | (r >> 16));
    return r & 0xFFFF;
}
static inline uint32_t z80_sbc16(Z80* c, uint32_t x, uint32_t y)
{
    uint32_t r = x - y - (c->f & 1);
    c->wz = (uint16_t)(x + 1);
    z80_flags(c, ((r >> 8) & 0xA8) | ((r & 0xFFFF) == 0 ? Z80_Z : 0u) | (((x ^ y ^ r) >> 8) & Z80_H) |
                     ((((x ^ y) & (x ^ r)) >> 13) & Z80_P) | Z80_N | ((r >> 16) & 1));
    return r & 0xFFFF;
}
static inline void z80_daa(Z80* c)
{
    uint32_t a = c->a, fix = 0, carry = c->f & Z80_C, r;
    if ((c->f & Z80_H) || (a & 15) > 9)
        fix = 6;
    if (carry || a > 0x99)
    {
        fix |= 0x60;
        carry = Z80_C;
    }
    r = (c->f & Z80_N) ? a - fix : a + fix;
    z80_flags(c, z80_sz(r) | z80_parity(r & 0xFF) | ((a ^ r) & Z80_H) | (c->f & Z80_N) | carry);
    c->a = (uint8_t)r;
}
/* The CB group's shifts and rotates: RLC RRC RL RR SLA SRA SLL SRL */
static inline uint32_t z80_shift(Z80* c, uint32_t kind, uint32_t v)
{
    uint32_t r, out = (kind & 1) ? v & 1 : v >> 7;
    switch (kind)
    {
    case 0: r = v << 1 | v >> 7; break;
    case 1: r = v >> 1 | v << 7; break;
    case 2: r = v << 1 | (c->f & 1); break;
    case 3: r = v >> 1 | (c->f & 1u) << 7; break;
    case 4: r = v << 1; break;
    case 5: r = v >> 1 | (v & 0x80); break;
    case 6: r = v << 1 | 1; break;
    default: r = v >> 1; break;
    }
    r &= 0xFF;
    z80_flags(c, z80_sz(r) | z80_parity(r) | out);
    return r;
}
/* RLCA RRCA RLA RRA: as above, but S, Z and P stay */
static inline void z80_shift_a(Z80* c, uint32_t kind)
{
    uint32_t old = c->f;
    c->a = (uint8_t)z80_shift(c, kind, c->a);
    z80_flags(c, (old & (Z80_S | Z80_Z | Z80_P)) | (c->a & 0x28) | (c->f & Z80_C));
}
/* yx: where the flags Y and X come from */
static inline void z80_bit(Z80* c, uint32_t bit, uint32_t v, uint32_t yx)
{
    uint32_t r = v & (1u << bit);
    z80_flags(c, (r & Z80_S) | (r ? 0u : (uint32_t)(Z80_Z | Z80_P)) | (yx & 0x28) | Z80_H | (c->f & Z80_C));
}
static inline void z80_scf_ccf(Z80* c, uint32_t invert)
{
    uint32_t yx = ((c->q ^ c->f) | c->a) & 0x28, old = c->f & Z80_C;
    z80_flags(c, (c->f & (Z80_S | Z80_Z | Z80_P)) | yx | (invert ? (old ? Z80_H : Z80_C) : Z80_C));
}

/* ---- block instructions: one round; 1: it isn't finished ---- */

static inline int z80_ldx(Z80* c, uint32_t step) /* step: 1 (LDI, LDIR) or 0xFFFF (LDD, LDDR) */
{
    uint32_t hl = Z80_PAIR(c->h, c->l), de = Z80_PAIR(c->d, c->e), bc = Z80_PAIR(c->b, c->c) - 1, v = z80_rd(c, hl), n;
    z80_wr(c, de, v);
    z80_idle(c, 2);
    hl += step;
    de += step;
    c->h = (uint8_t)(hl >> 8), c->l = (uint8_t)hl;
    c->d = (uint8_t)(de >> 8), c->e = (uint8_t)de;
    c->b = (uint8_t)(bc >> 8), c->c = (uint8_t)bc;
    n = v + c->a;
    z80_flags(c, (c->f & (Z80_S | Z80_Z | Z80_C)) | (n & Z80_X) | ((n << 4) & Z80_Y) | ((bc & 0xFFFF) ? Z80_P : 0u));
    return (bc & 0xFFFF) != 0;
}
static inline int z80_cpx(Z80* c, uint32_t step)
{
    uint32_t hl = Z80_PAIR(c->h, c->l), bc = Z80_PAIR(c->b, c->c) - 1, v = z80_rd(c, hl), r = c->a - v, h, n;
    z80_idle(c, 5);
    hl += step;
    c->wz = (uint16_t)(c->wz + step);
    c->h = (uint8_t)(hl >> 8), c->l = (uint8_t)hl;
    c->b = (uint8_t)(bc >> 8), c->c = (uint8_t)bc;
    h = (c->a ^ v ^ r) & Z80_H;
    n = r - (h >> 4);
    z80_flags(c, (r & Z80_S) | ((r & 0xFF) == 0 ? Z80_Z : 0u) | h | (n & Z80_X) | ((n << 4) & Z80_Y) |
                     ((bc & 0xFFFF) ? Z80_P : 0u) | Z80_N | (c->f & Z80_C));
    return (bc & 0xFFFF) != 0 && (r & 0xFF) != 0;
}
static inline void z80_block_io_flags(Z80* c, uint32_t v, uint32_t k)
{
    z80_flags(c, z80_sz(c->b) | ((v >> 6) & Z80_N) | (k > 0xFF ? (uint32_t)(Z80_H | Z80_C) : 0u) | z80_parity((k & 7) ^ c->b));
}
static inline int z80_inx(Z80* c, uint32_t step)
{
    uint32_t bc = Z80_PAIR(c->b, c->c), hl = Z80_PAIR(c->h, c->l), v;
    z80_idle(c, 1);
    v = z80_in(c, bc);
    z80_wr(c, hl, v);
    c->wz = (uint16_t)(bc + step);
    c->b--;
    hl += step;
    c->h = (uint8_t)(hl >> 8), c->l = (uint8_t)hl;
    z80_block_io_flags(c, v, v + ((c->c + step) & 0xFF));
    return c->b != 0;
}
static inline int z80_outx(Z80* c, uint32_t step)
{
    uint32_t hl = Z80_PAIR(c->h, c->l), bc, v;
    z80_idle(c, 1);
    v = z80_rd(c, hl);
    c->b--;
    bc = Z80_PAIR(c->b, c->c);
    z80_out(c, bc, v);
    c->wz = (uint16_t)(bc + step);
    hl += step;
    c->h = (uint8_t)(hl >> 8), c->l = (uint8_t)hl;
    z80_block_io_flags(c, v, v + c->l);
    return c->b != 0;
}
/* A repeating one (LDIR, CPIR...) that isn't finished goes back to its own start, `pc`: 5 cycles
 * more, and some flags show that address. io: INIR and its kin also touch H and P.
 *
 * The part for `io` is DERIVED FROM MAME's z80_device::block_io_interrupted_flags (github.com/mamedev/mame,
 * src/devices/cpu/z80/z80.cpp, compared with commit f8e4e45120768779b55cdfd682e505f26216baf3), which is
 *   license:BSD-3-Clause, copyright-holders:Juergen Buchmueller
 * Modified for RecompArch, Dec 22 2026: works on one flag byte. The licence:
 *   Redistribution and use in source and binary forms, with or without modification, are permitted
 *   provided that the following conditions are met:
 *   1. Redistributions of source code must retain the above copyright notice, this list of conditions
 *      and the following disclaimer.
 *   2. Redistributions in binary form must reproduce the above copyright notice, this list of conditions
 *      and the following disclaimer in the documentation and/or other materials provided with the
 *      distribution.
 *   3. Neither the name of the copyright holder nor the names of its contributors may be used to endorse
 *      or promote products derived from this software without specific prior written permission.
 *   THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND ANY EXPRESS OR IMPLIED
 *   WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A
 *   PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR
 *   ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
 *   LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 *   INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR
 *   TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF
 *   ADVISED OF THE POSSIBILITY OF SUCH DAMAGE. */
static inline void z80_block_again(Z80* c, uint32_t pc, int io)
{
    uint32_t f = (c->f & ~0x28u) | ((pc >> 8) & 0x28);
    z80_idle(c, 5);
    c->wz = (uint16_t)(pc + 1);
    if (io)
    {
        uint32_t b = c->b;
        if (f & Z80_C)
        {
            f &= ~(uint32_t)Z80_H;
            if (f & Z80_N)
            {
                f |= (b & 15) == 0 ? Z80_H : 0u;
                b--;
            }
            else
            {
                f |= (b & 15) == 15 ? Z80_H : 0u;
                b++;
            }
        }
        f ^= z80_parity(b & 7) ^ Z80_P;
    }
    z80_flags(c, f);
}

/* ---- interrupts ---- */

/* Is one to be taken before the next instruction? */
static inline int z80_irq_ready(const Z80* c) { return c->nmi_pending || (c->int_line && c->iff1 && !c->after_ei); }

int z80_interrupt(Z80* c); /* takes it, if there is one; 1: it did */
void z80_reset(Z80* c);

#ifdef Z80_IMPLEMENT /* defined in one file per console: the interpreter's */

int z80_interrupt(Z80* c)
{
    uint32_t vector;
    if (!z80_irq_ready(c))
        return 0;
    c->halted = 0; /* pc is behind the HALT already */
    if (c->after_ld_a_ir)
        c->f &= (uint8_t)~Z80_P;
    c->after_ld_a_ir = c->after_ei = c->q = 0;
    c->r = (uint8_t)((c->r & 0x80) | ((c->r + 1) & 0x7F));
    if (c->nmi_pending)
    {
        c->nmi_pending = 0;
        c->iff1 = 0;
        z80_idle(c, 5);
        z80_push(c, c->pc);
        c->pc = c->wz = 0x66;
        return 1;
    }
    c->iff1 = c->iff2 = 0;
    vector = Z80_INT_VECTOR(c);
    z80_idle(c, 7);
    z80_push(c, c->pc);
    if (c->im == 2)
    {
        uint32_t at = Z80_PAIR(c->i, vector), to = z80_rd(c, at);
        to |= z80_rd(c, at + 1) << 8;
        c->pc = (uint16_t)to;
    }
    else /* mode 0: the byte is taken for an RST, the only thing consoles ever put there */
        c->pc = c->im == 1 ? 0x38 : (uint16_t)(vector & 0x38);
    c->wz = c->pc;
    return 1;
}

void z80_reset(Z80* c)
{
    c->pc = 0;
    c->i = c->r = 0;
    c->iff1 = c->iff2 = c->im = 0;
    c->q = c->after_ei = c->after_ld_a_ir = c->halted = c->nmi_pending = 0;
    c->sp = 0xFFFF;
    c->a = c->f = 0xFF;
}

#endif /* Z80_IMPLEMENT */
#endif
