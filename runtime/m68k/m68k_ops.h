/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What the 68000's instructions compute, and its exceptions. Included by the interpreter that
 * tools/m68k/gen_interp.py makes and by recompiled game code, after the console's bus header.
 *
 * THE BUS HEADER defines (a console's own; tools/m68k_test/test_bus.h is the smallest example):
 *   M68K_RD16(c, addr, fc)         one word; addr is even, 24 bits
 *   M68K_RD8(c, addr, fc)          one byte
 *   M68K_WR16(c, addr, v, fc)      M68K_WR8(c, addr, v, fc)
 *   M68K_IFETCH(c, addr)           a word of the program (interpreter)
 *   M68K_IFETCH_TIME(c, addr)      the same access when its value is known already (recompiled code)
 *   M68K_IDLE(c, n)                n cycles without a bus access
 *   M68K_TAS(c, addr, fc)          TAS's locked read and write; returns the byte read
 *   M68K_IACK(c, level)            an interrupt is taken; returns its vector number (24 + level on
 *                                  both consoles: "autovector")
 *   M68K_RESET_LINE(c)             the RESET instruction
 * Each is called when c->cycles is the moment the access starts; the 4 cycles it takes are added
 * here afterwards. A bus that makes the processor wait adds the wait to c->cycles itself.
 * fc: 1 user data, 2 user program, 5 supervisor data, 6 supervisor program. */
#ifndef RECOMPARCH_M68K_OPS_H
#define RECOMPARCH_M68K_OPS_H

#include "m68k_state.h"

/* 1: an odd word access raises the address error a 68000 raises. A console whose games never do
 * that may define it as 0 and save the checks. */
#ifndef M68K_FAULTS
#define M68K_FAULTS 1
#endif

static inline int m68k_odd(uint32_t a) { return M68K_FAULTS && (a & 1); }

#define M68K_FC_DATA(c) ((c)->s ? 5u : 1u)
#define M68K_FC_PROG(c) ((c)->s ? 6u : 2u)
#define M68K_BUS(a) ((a) & 0xFFFFFFu)

static inline uint32_t m68k_rd16(M68k* c, uint32_t a, uint32_t fc)
{
    uint32_t v = M68K_RD16(c, M68K_BUS(a), fc);
    c->cycles += 4;
    return v;
}
static inline uint32_t m68k_rd8(M68k* c, uint32_t a, uint32_t fc)
{
    uint32_t v = M68K_RD8(c, M68K_BUS(a), fc);
    c->cycles += 4;
    return v;
}
static inline void m68k_wr16(M68k* c, uint32_t a, uint32_t v)
{
    M68K_WR16(c, M68K_BUS(a), v & 0xFFFFu, M68K_FC_DATA(c));
    c->cycles += 4;
}
static inline void m68k_wr8(M68k* c, uint32_t a, uint32_t v)
{
    M68K_WR8(c, M68K_BUS(a), v & 0xFFu, M68K_FC_DATA(c));
    c->cycles += 4;
}
static inline uint32_t m68k_fetch(M68k* c, uint32_t a)
{
    uint32_t v = M68K_IFETCH(c, M68K_BUS(a));
    c->cycles += 4;
    return v;
}
static inline void m68k_fetch_time(M68k* c, uint32_t a)
{
    M68K_IFETCH_TIME(c, M68K_BUS(a));
    c->cycles += 4;
}
static inline void m68k_idle(M68k* c, uint32_t n)
{
    M68K_IDLE(c, n);
    c->cycles += n;
}

/* ---- arithmetic; `bits` is always a constant (8, 16, 32) ---- */

#define M68K_MASK(bits) (0xFFFFFFFFu >> (32 - (bits)))
#define M68K_MSB(v, bits) (((v) >> ((bits) - 1)) & 1u)

static inline uint32_t m68k_sx8(uint32_t v) { return (uint32_t)(int32_t)(int8_t)v; }
static inline uint32_t m68k_sx16(uint32_t v) { return (uint32_t)(int32_t)(int16_t)v; }

/* N and Z from a result, V and C cleared: MOVE, AND, OR, TST... */
static inline void m68k_logic_flags(M68k* c, uint32_t r, int bits)
{
    c->n = (uint8_t)M68K_MSB(r, bits);
    c->z = (r & M68K_MASK(bits)) == 0;
    c->v = 0;
    c->c = 0;
}

static inline uint32_t m68k_add(M68k* c, uint32_t s, uint32_t d, uint32_t x, int bits)
{
    uint32_t m = M68K_MASK(bits), r;
    s &= m;
    d &= m;
    r = (s + d + x) & m;
    c->c = c->x = (uint8_t)M68K_MSB((s & d) | ((s | d) & ~r), bits);
    c->v = (uint8_t)M68K_MSB((s ^ r) & (d ^ r), bits);
    c->n = (uint8_t)M68K_MSB(r, bits);
    return r;
}

static inline uint32_t m68k_add_z(M68k* c, uint32_t s, uint32_t d, int bits)
{
    uint32_t r = m68k_add(c, s, d, 0, bits);
    c->z = r == 0;
    return r;
}
static inline uint32_t m68k_logic(M68k* c, uint32_t r, int bits)
{
    m68k_logic_flags(c, r, bits);
    return r & M68K_MASK(bits);
}

/* d - s - x; sets N V C, not Z (the callers differ there) and not X (CMP leaves it alone). */
static inline uint32_t m68k_sub_nvc(M68k* c, uint32_t s, uint32_t d, uint32_t x, int bits)
{
    uint32_t m = M68K_MASK(bits), r;
    s &= m;
    d &= m;
    r = (d - s - x) & m;
    c->c = (uint8_t)M68K_MSB((s & ~d) | ((s | ~d) & r), bits);
    c->v = (uint8_t)M68K_MSB((s ^ d) & (r ^ d), bits);
    c->n = (uint8_t)M68K_MSB(r, bits);
    return r;
}
static inline uint32_t m68k_sub(M68k* c, uint32_t s, uint32_t d, int bits)
{
    uint32_t r = m68k_sub_nvc(c, s, d, 0, bits);
    c->x = c->c;
    c->z = r == 0;
    return r;
}
static inline void m68k_cmp(M68k* c, uint32_t s, uint32_t d, int bits)
{
    c->z = m68k_sub_nvc(c, s, d, 0, bits) == 0;
}
/* ADDX, SUBX, NEGX: Z is only ever cleared, so a run of them tells whether all of it was zero. */
static inline uint32_t m68k_addx(M68k* c, uint32_t s, uint32_t d, int bits)
{
    uint32_t r = m68k_add(c, s, d, c->x, bits);
    if (r)
        c->z = 0;
    return r;
}
static inline uint32_t m68k_subx(M68k* c, uint32_t s, uint32_t d, int bits)
{
    uint32_t r = m68k_sub_nvc(c, s, d, c->x, bits);
    c->x = c->c;
    if (r)
        c->z = 0;
    return r;
}

/* Decimal arithmetic. The manual leaves N and V undefined; real chips set N from the result and
 * V from the correction step, and the published tests check both. */
static inline uint32_t m68k_abcd(M68k* c, uint32_t s, uint32_t d)
{
    uint32_t sum = (s & 0xFF) + (d & 0xFF) + c->x;                 /* binary sum               */
    uint32_t half = ((s & 15) + (d & 15) + c->x > 9) ? 6 : 0;      /* low digit went over 9    */
    uint32_t r = sum + half;
    uint32_t carry = r > 0x9F;
    if (carry)
        r += 0x60;
    c->v = (uint8_t)(((~sum & r) >> 7) & 1);
    c->n = (r >> 7) & 1;
    c->c = c->x = (uint8_t)carry;
    if (r & 0xFF)
        c->z = 0;
    return r & 0xFF;
}
static inline uint32_t m68k_sbcd(M68k* c, uint32_t s, uint32_t d)
{
    int32_t diff = (int32_t)(d & 0xFF) - (int32_t)(s & 0xFF) - c->x;
    int32_t r = diff;
    uint32_t borrow = diff < 0;
    if ((int32_t)(d & 15) - (int32_t)(s & 15) - c->x < 0)
        r -= 6;
    if (borrow)
        r -= 0x60;
    c->c = c->x = (uint8_t)(borrow || r < (borrow ? -0x160 + 0x60 : 0));
    c->v = (uint8_t)((((uint32_t)diff & ~(uint32_t)r) >> 7) & 1);
    c->n = ((uint32_t)r >> 7) & 1;
    if (r & 0xFF)
        c->z = 0;
    return (uint32_t)r & 0xFF;
}

/* Shifts and rotates by n (0-63) places. */
static inline uint32_t m68k_shift_end(M68k* c, uint32_t r, int bits)
{
    c->n = (uint8_t)M68K_MSB(r, bits);
    c->z = (r & M68K_MASK(bits)) == 0;
    return r & M68K_MASK(bits);
}
static inline uint32_t m68k_asl(M68k* c, uint32_t v, uint32_t n, int bits)
{
    uint32_t m = M68K_MASK(bits);
    uint64_t w;
    v &= m;
    c->v = 0;
    c->c = 0;
    if (n == 0)
        return m68k_shift_end(c, v, bits);
    w = n < 64 ? (uint64_t)v << (n > 32 ? 33 : n) : 0; /* 33: everything has left                */
    c->c = c->x = n <= (uint32_t)bits ? (uint8_t)((w >> bits) & 1) : 0;
    /* V: the top bit changed at any point on the way */
    if (n >= (uint32_t)bits)
        c->v = v != 0;
    else
    {
        uint32_t top = (m << (uint32_t)(bits - 1 - (int)n)) & m;
        c->v = (v & top) != 0 && (v & top) != top;
    }
    return m68k_shift_end(c, (uint32_t)w, bits);
}
static inline uint32_t m68k_lsl(M68k* c, uint32_t v, uint32_t n, int bits)
{
    uint64_t w;
    v &= M68K_MASK(bits);
    c->v = 0;
    c->c = 0;
    if (n == 0)
        return m68k_shift_end(c, v, bits);
    w = (uint64_t)v << (n > 32 ? 33 : n);
    c->c = c->x = n <= (uint32_t)bits ? (uint8_t)((w >> bits) & 1) : 0;
    return m68k_shift_end(c, (uint32_t)w, bits);
}
static inline uint32_t m68k_lsr(M68k* c, uint32_t v, uint32_t n, int bits)
{
    uint64_t w = v & M68K_MASK(bits);
    c->v = 0;
    c->c = 0;
    if (n == 0)
        return m68k_shift_end(c, (uint32_t)w, bits);
    c->c = c->x = n <= 32 ? (uint8_t)((w >> (n - 1)) & 1) : 0;
    return m68k_shift_end(c, n < 33 ? (uint32_t)(w >> n) : 0, bits);
}
static inline uint32_t m68k_asr(M68k* c, uint32_t v, uint32_t n, int bits)
{
    int64_t w = bits == 8 ? (int64_t)(int8_t)v : bits == 16 ? (int64_t)(int16_t)v : (int64_t)(int32_t)v;
    c->v = 0;
    c->c = 0;
    if (n == 0)
        return m68k_shift_end(c, (uint32_t)w, bits);
    if (n > 40)
        n = 40; /* everything is the sign by then */
    c->c = c->x = (uint8_t)((w >> (n - 1)) & 1);
    return m68k_shift_end(c, (uint32_t)(w >> n), bits);
}
static inline uint32_t m68k_rol(M68k* c, uint32_t v, uint32_t n, int bits)
{
    uint32_t m = M68K_MASK(bits), k = n & (uint32_t)(bits - 1);
    v &= m;
    if (k)
        v = ((v << k) | (v >> ((uint32_t)bits - k))) & m;
    c->v = 0;
    c->c = n ? v & 1 : 0;
    return m68k_shift_end(c, v, bits);
}
static inline uint32_t m68k_ror(M68k* c, uint32_t v, uint32_t n, int bits)
{
    uint32_t m = M68K_MASK(bits), k = n & (uint32_t)(bits - 1);
    v &= m;
    if (k)
        v = ((v >> k) | (v << ((uint32_t)bits - k))) & m;
    c->v = 0;
    c->c = n ? (uint8_t)M68K_MSB(v, bits) : 0;
    return m68k_shift_end(c, v, bits);
}
/* ROXL / ROXR turn X and the value together: one bit more than the operand has. */
static inline uint32_t m68k_roxl(M68k* c, uint32_t v, uint32_t n, int bits)
{
    uint64_t w = (uint64_t)(v & M68K_MASK(bits)) | (uint64_t)c->x << bits;
    uint32_t k = n % (uint32_t)(bits + 1);
    if (k)
        w = ((w << k) | (w >> ((uint32_t)bits + 1 - k))) & (((uint64_t)2 << bits) - 1);
    c->v = 0;
    c->c = c->x = (uint8_t)((w >> bits) & 1);
    return m68k_shift_end(c, (uint32_t)w, bits);
}
static inline uint32_t m68k_roxr(M68k* c, uint32_t v, uint32_t n, int bits)
{
    uint64_t w = (uint64_t)(v & M68K_MASK(bits)) | (uint64_t)c->x << bits;
    uint32_t k = n % (uint32_t)(bits + 1);
    if (k)
        w = ((w >> k) | (w << ((uint32_t)bits + 1 - k))) & (((uint64_t)2 << bits) - 1);
    c->v = 0;
    c->c = c->x = (uint8_t)((w >> bits) & 1);
    return m68k_shift_end(c, (uint32_t)w, bits);
}

/* The index of d8(An,Xn): `ext` is the instruction's extension word. */
static inline uint32_t m68k_index(const M68k* c, uint32_t ext)
{
    uint32_t r = (ext & 0x8000) ? c->a[(ext >> 12) & 7] : c->d[(ext >> 12) & 7];
    return ((ext & 0x0800) ? r : m68k_sx16(r)) + m68k_sx8(ext);
}

/* MULU, MULS: 2 cycles more for every 1 in the source (MULU), or for every place where two
 * neighbouring bits of it differ (MULS). */
static inline uint32_t m68k_ones16(uint32_t v)
{
    v = (v & 0x5555) + ((v >> 1) & 0x5555);
    v = (v & 0x3333) + ((v >> 2) & 0x3333);
    v = (v & 0x0F0F) + ((v >> 4) & 0x0F0F);
    return (v & 0x1F) + ((v >> 8) & 0x1F);
}
static inline uint32_t m68k_mulu_idle(uint32_t s) { return 34 + 2 * m68k_ones16(s & 0xFFFF); }
static inline uint32_t m68k_muls_idle(uint32_t s) { return 34 + 2 * m68k_ones16((s ^ (s << 1)) & 0xFFFF); }

/* DIVU and DIVS take a time that depends on the numbers. m68k_divu_idle and m68k_divs_idle are DERIVED FROM
 *   "Compute exact number of CPU cycles taken by DIVU and DIVS on a 68000 processor",
 *   Copyright (c) 2005 by Jorge Cwik, pasti@fxatari.com,
 *   free software under the GNU General Public License, version 2 or (at your option) any later version;
 *   used here under GPL-3.0-or-later.
 * The copy compared with: github.com/dirkwhoffmann/Moira, commit 990e3d574a12bfed5d8c8a7868ca9afb371a2824,
 * Tests/ThirdParty/UAE/src/newcpu_common.cpp (getDivu68kCycles, getDivs68kCycles).
 * Modified for RecompArch, Dec 22 2026: only the MC68000's times; they count the pause without the
 * program word read; long division with a 16-bit remainder instead of a shifted divisor; DIVS counts its
 * zeros with m68k_ones16; the constants fitted again to the times in SingleStepTests/m68000 (MIT), where
 * the rules are exact for every case (1,513 divisions that fit, 1,551 that don't):
 * DIVU: 72 cycles, and for each of the quotient's 15 upper bits 2 more if it is 1, 4 more if it is 0,
 *       nothing if the remainder had its top bit set before the step (the chip needn't compare then).
 * DIVS: 116 cycles, 2 more for each 0 among the 15 upper bits of the quotient's size; 6 more for a
 *       negative number divided, 2 more for a negative divisor, 4 more (not 8) if both are.
 * A quotient that doesn't fit is noticed early: 6 cycles; DIVS 12, or 14 for a negative number. */
static inline uint32_t m68k_divu_idle(uint32_t d, uint32_t s)
{
    uint32_t rest = d >> 16, cycles = 72;
    int bit;
    if (rest >= s)
        return 6;
    for (bit = 15; bit > 0; bit--) /* long division, one bit of d at a time */
    {
        const uint32_t top = rest & 0x8000;
        rest = rest * 2 + ((d >> bit) & 1);
        if (!top)
            cycles += rest >= s ? 2 : 4;
        if (rest >= s)
            rest -= s;
    }
    return cycles;
}
static inline uint32_t m68k_divs_idle(uint32_t d, uint32_t s)
{
    const uint32_t minus_d = d >> 31, minus_s = (s >> 15) & 1;
    const uint32_t size_d = minus_d ? 0u - d : d, size_s = minus_s ? 0x10000 - (s & 0xFFFF) : s & 0xFFFF;
    if ((size_d >> 16) >= size_s)
        return minus_d ? 14 : 12;
    return 116 + 2 * (15 - m68k_ones16((size_d / size_s) >> 1)) + (minus_d ? (minus_s ? 4 : 6) : minus_s * 2);
}

/* Division: 32 by 16 bits, 16-bit quotient below, remainder above. A quotient that doesn't fit
 * leaves the register alone and sets V (N comes out set, Z clear, on real chips). */
static inline void m68k_divu(M68k* c, uint32_t* d, uint32_t s)
{
    uint32_t v = *d;
    c->c = 0;
    if ((v >> 16) >= s)
    {
        c->v = 1;
        c->n = 1;
        c->z = 0;
        return;
    }
    *d = (v % s) << 16 | v / s;
    m68k_logic_flags(c, v / s, 16);
}
static inline void m68k_divs(M68k* c, uint32_t* d, uint32_t s)
{
    int64_t v = (int32_t)*d, w = (int16_t)s, q = v / w, r = v % w;
    c->c = 0;
    if (q > 32767 || q < -32768)
    {
        c->v = 1;
        c->n = 1;
        c->z = 0;
        return;
    }
    *d = ((uint32_t)r & 0xFFFF) << 16 | ((uint32_t)q & 0xFFFF);
    m68k_logic_flags(c, (uint32_t)q, 16);
}
static inline void m68k_chk_flags(M68k* c, uint32_t v, uint32_t bound)
{
    (void)bound;
    c->n = (uint8_t)(v >> 31);
    c->z = v == 0;
    c->v = c->c = 0;
}

/* ---- jumps and exceptions ---- */

/* The first two words at a new place are read. */
static inline void m68k_jump(M68k* c, uint32_t to)
{
    c->pc = to;
    c->ird = (uint16_t)m68k_fetch(c, to);
    c->irc = (uint16_t)m68k_fetch(c, to + 2);
}

void m68k_exception(M68k* c, uint32_t vector, uint32_t pc);
/* After an instruction that began with the trace bit set. */
void m68k_trace(M68k* c);
void m68k_address_error(M68k* c, uint32_t op, uint32_t addr, uint32_t fc, uint32_t read, uint32_t pc);
/* Is an interrupt waiting that the mask lets through? Level 7 can't be masked, but counts once. */
static inline int m68k_irq_ready(const M68k* c)
{
    return c->irq == 7 ? c->irq_nmi : c->irq > c->ipl_mask;
}
/* Between instructions: takes a waiting interrupt. 1: one was taken. */
int m68k_interrupt(M68k* c);
/* The same without asking whether one waits: for a bus that decides that itself. */
void m68k_take_interrupt(M68k* c, uint32_t level);
void m68k_reset(M68k* c);

#ifdef M68K_IMPLEMENT /* defined in one file per console: the interpreter's */

static void m68k_to_handler(M68k* c, uint32_t vector)
{
    uint32_t to = m68k_rd16(c, vector * 4, 5) << 16;
    to |= m68k_rd16(c, vector * 4 + 2, 5);
    if (to & 1)
    {
        /* The handler's own address is odd: a fault inside the address error handler stops the
         * processor for good; any other becomes an address error. */
        if (vector == 2 || vector == 3)
            c->halted = 1;
        else
            m68k_address_error(c, c->ird, to, 6, 1, to);
        return;
    }
    c->pc = to;
    c->ird = (uint16_t)m68k_fetch(c, to);
    m68k_idle(c, 2);
    c->irc = (uint16_t)m68k_fetch(c, to + 2);
}

/* TRAP, illegal opcodes, privilege violations, division by zero...: the program counter and the
 * status register go on the supervisor's stack. The caller has charged the idle cycles before. */
void m68k_exception(M68k* c, uint32_t vector, uint32_t pc)
{
    uint32_t sr = m68k_get_sr(c);
    if (vector == 4 || vector == 8 || vector == 10 || vector == 11)
        c->no_trace = 1;
    m68k_set_s(c, 1);
    c->t = 0;
    c->a[7] -= 6;
    if (c->a[7] & 1)
    {
        m68k_address_error(c, c->ird, c->a[7] + 4, 5, 0, pc);
        return;
    }
    m68k_wr16(c, c->a[7] + 4, pc);
    m68k_wr16(c, c->a[7], sr);
    m68k_wr16(c, c->a[7] + 2, pc >> 16);
    m68k_to_handler(c, vector);
}

void m68k_trace(M68k* c)
{
    if (c->stopped) /* STOP doesn't wait then; go on behind it */
        c->pc += 4;
    c->stopped = 0;
    m68k_idle(c, 4);
    m68k_exception(c, 9, c->pc);
}

/* A word access to an odd address. More is saved than for other exceptions: what was being done
 * (read or write, program or data), the address, and the opcode. */
void m68k_address_error(M68k* c, uint32_t op, uint32_t addr, uint32_t fc, uint32_t read, uint32_t pc)
{
    uint32_t sr = m68k_get_sr(c), sp;
    c->no_trace = 1;
    c->cycles += 4; /* the access that failed takes its time all the same */
    m68k_idle(c, 8);
    m68k_set_s(c, 1);
    c->t = 0;
    sp = c->a[7] -= 14;
    if (sp & 1)
    {
        c->halted = 1;
        return;
    }
    m68k_wr16(c, sp + 12, pc);
    m68k_wr16(c, sp + 8, sr);
    m68k_wr16(c, sp + 10, pc >> 16);
    m68k_wr16(c, sp + 6, op);
    m68k_wr16(c, sp + 4, addr);
    m68k_wr16(c, sp, (op & 0xFFE0u) | read << 4 | fc);
    m68k_wr16(c, sp + 2, addr >> 16);
    m68k_to_handler(c, 3);
}

void m68k_take_interrupt(M68k* c, uint32_t level)
{
    uint32_t sr, vector;
    sr = m68k_get_sr(c);
    if (c->stopped) /* go on behind the STOP */
        c->pc += 4;
    c->stopped = 0;
    m68k_idle(c, 6);
    m68k_set_s(c, 1);
    c->t = 0;
    c->ipl_mask = (uint8_t)level;
    c->a[7] -= 6;
    if (c->a[7] & 1)
    {
        m68k_address_error(c, c->ird, c->a[7] + 4, 5, 0, c->pc);
        return;
    }
    m68k_wr16(c, c->a[7] + 4, c->pc);
    vector = M68K_IACK(c, level);
    c->cycles += 4;
    m68k_idle(c, 4);
    m68k_wr16(c, c->a[7], sr);
    m68k_wr16(c, c->a[7] + 2, c->pc >> 16);
    m68k_to_handler(c, vector);
}

int m68k_interrupt(M68k* c)
{
    const uint32_t level = c->irq;
    if (!m68k_irq_ready(c))
        return 0;
    if (level == 7)
        c->irq_nmi = 0;
    m68k_take_interrupt(c, level);
    return 1;
}

/* Power-on and the reset line: the stack pointer and the start address come from the first two
 * longs of memory. The other registers keep what they held. */
void m68k_reset(M68k* c)
{
    uint32_t v;
    c->stopped = c->halted = 0;
    c->irq = c->irq_nmi = 0;
    c->t = 0;
    m68k_set_s(c, 1);
    c->ipl_mask = 7;
    m68k_idle(c, 16);
    v = m68k_rd16(c, 0, 6) << 16;
    c->a[7] = v | m68k_rd16(c, 2, 6);
    v = m68k_rd16(c, 4, 6) << 16;
    v |= m68k_rd16(c, 6, 6);
    m68k_jump(c, v);
}

#endif /* M68K_IMPLEMENT */
#endif
