/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What V30MZ instructions compute and how long they take, for the interpreter and for recompiled code (both
 * written out by tools/v30mz). Plain C, no library calls.
 *
 * Rewritten for RecompArch (Dec 2026, by Claude Opus 5.6 for Flankrat) from the V30MZ of MesenCE
 * (https://github.com/nesdev-org/MesenCE, commit b21adf2), Copyright (C) 2014-2026 Sour, 2026 contributors,
 * GPL-3.0-or-later:
 * Core/WS/WsCpu.cpp (flags, also those the manual calls undefined, the order of accesses, clocks) and
 * Core/WS/WsCpuPrefetch.cpp (the bytes fetched ahead). MesenCE checks both against WonderSwan test programs.
 *
 * The console's bus header comes first and defines, for 20-bit addresses:
 *   V30_RD8(c, addr), V30_WR8(c, addr, value)
 *   V30_RD16(c, addr), V30_WR16(c, addr, value)   even addresses where V30_WORD_BUS says yes
 *   V30_FETCH(c, addr)        a byte of the program, for the interpreter
 *   V30_WORD_BUS(c, addr)     is the memory there 16 bits wide?
 *   V30_WAITS(c, addr)        clocks per fetch of program bytes there, at least 1
 *   V30_IN8(c, port), V30_OUT8(c, port, value), V30_IN16, V30_OUT16, V30_WORD_PORT(c, port)
 *   V30_VECTOR(c)             the number of the interrupt that is asked for
 * An access happens at the moment c->cycles says. */
#ifndef RECOMPARCH_V30MZ_OPS_H
#define RECOMPARCH_V30MZ_OPS_H

#include "v30mz_state.h"

/* ---- time: up to 16 bytes of program are fetched ahead whenever the bus is free ---- */
static inline void v30_tick(V30* c)
{
    uint32_t addr;
    c->cycles++;
    c->q_wait++;
    if (c->q_size >= 16)
        return;
    addr = (((uint32_t)c->q_cs << 4) + c->q_ip) & 0xFFFFFu;
    if (c->q_wait < V30_WAITS(c, addr))
        return;
    c->q_wait = 0;
    c->q_data[c->q_ip & 15] = (uint8_t)V30_FETCH(c, addr); /* the byte as it is now: a later write doesn't change it */
    c->q_ip++;
    if (++c->q_size < 16 && (c->q_ip & 1) && V30_WORD_BUS(c, addr)) /* an even address: two bytes at once */
    {
        c->q_data[c->q_ip & 15] = (uint8_t)V30_FETCH(c, addr + 1); /* addr is even here: addr + 1 stays below 100000 */
        c->q_ip++;
        c->q_size++;
    }
}
static inline void v30_idle(V30* c, uint32_t clocks)
{
    while (clocks--)
        v30_tick(c);
}
static inline void v30_took(V30* c, uint32_t bytes) /* the instruction reads its next bytes */
{
    while (bytes--)
    {
        while (c->q_size < 2)
            v30_tick(c);
        c->q_size--;
    }
}
static inline void v30_flush(V30* c) /* after every jump: what was fetched is of no use */
{
    c->q_cs = c->s[V30_CS];
    c->q_ip = c->ip;
    c->q_size = c->q_wait = 0;
}
/* A repeated instruction puts its own byte back in front. A full queue drops its last byte for it, and that byte's
 * place is the one the opcode goes into. The queue always ends at q_ip and starts at the instruction's place, so that
 * place is q_ip - q_size (recompiled code doesn't keep c->ip up to date in the middle of a block). */
static inline void v30_refetch(V30* c, uint32_t op)
{
    if (c->q_size >= 16)
    {
        c->q_ip--;
        c->q_size--;
    }
    c->q_size++;
    c->q_data[(uint16_t)(c->q_ip - c->q_size) & 15] = (uint8_t)op;
}
/* Where the program is read: at ip in the segment of the last jump. MOV CS, x changes CS for data and for what a
 * call saves, but the chip goes on fetching where it was until the next jump. */
static inline uint32_t v30_code_addr(const V30* c)
{
    return (((uint32_t)c->q_cs << 4) + c->ip) & 0xFFFFFu;
}
/* The interpreter's program bytes: out of the queue, as they were when they were fetched (MesenCE's
 * WsCpuPrefetch::Read). A program that changes its own next bytes runs the old ones if they were fetched already. */
static inline uint32_t v30_code8(V30* c)
{
    uint32_t v;
    v30_took(c, 1);
    v = c->q_data[c->ip & 15];
    c->ip++;
    return v;
}
static inline uint32_t v30_code16(V30* c)
{
    uint32_t low = v30_code8(c);
    return low | v30_code8(c) << 8;
}

/* ---- memory and ports ---- */
static inline uint32_t v30_linear(uint32_t seg, uint32_t off)
{
    return ((seg << 4) + (off & 0xFFFFu)) & 0xFFFFFu;
}
static inline uint32_t v30_rd8(V30* c, uint32_t seg, uint32_t off)
{
    c->cycles++;
    return V30_RD8(c, v30_linear(seg, off)) & 0xFF;
}
static inline void v30_wr8(V30* c, uint32_t seg, uint32_t off, uint32_t v)
{
    c->cycles++;
    V30_WR8(c, v30_linear(seg, off), v & 0xFF);
}
static inline uint32_t v30_rd16(V30* c, uint32_t seg, uint32_t off)
{
    uint32_t addr = v30_linear(seg, off), low;
    if (!(addr & 1) && V30_WORD_BUS(c, addr))
    {
        c->cycles++;
        return V30_RD16(c, addr) & 0xFFFF;
    }
    low = v30_rd8(c, seg, off);
    return low | v30_rd8(c, seg, off + 1) << 8;
}
static inline void v30_wr16(V30* c, uint32_t seg, uint32_t off, uint32_t v)
{
    uint32_t addr = v30_linear(seg, off);
    if (!(addr & 1) && V30_WORD_BUS(c, addr))
    {
        c->cycles++;
        V30_WR16(c, addr, v & 0xFFFF);
        return;
    }
    v30_wr8(c, seg, off, v);
    v30_wr8(c, seg, off + 1, v >> 8);
}
static inline uint32_t v30_in8(V30* c, uint32_t port)
{
    c->cycles++;
    return V30_IN8(c, port & 0xFFFF) & 0xFF;
}
static inline void v30_out8(V30* c, uint32_t port, uint32_t v)
{
    c->cycles++;
    V30_OUT8(c, port & 0xFFFF, v & 0xFF);
}
static inline uint32_t v30_in16(V30* c, uint32_t port)
{
    uint32_t low;
    if (!(port & 1) && V30_WORD_PORT(c, port & 0xFFFF))
    {
        c->cycles++;
        return V30_IN16(c, port & 0xFFFF) & 0xFFFF;
    }
    low = v30_in8(c, port);
    return low | v30_in8(c, port + 1) << 8;
}
static inline void v30_out16(V30* c, uint32_t port, uint32_t v)
{
    if (!(port & 1) && V30_WORD_PORT(c, port & 0xFFFF))
    {
        c->cycles++;
        V30_OUT16(c, port & 0xFFFF, v & 0xFFFF);
        return;
    }
    v30_out8(c, port, v);
    v30_out8(c, port + 1, v >> 8);
}
static inline void v30_push(V30* c, uint32_t v)
{
    c->r[V30_SP] -= 2;
    v30_wr16(c, c->s[V30_SS], c->r[V30_SP], v);
}
static inline uint32_t v30_pop(V30* c)
{
    uint32_t v = v30_rd16(c, c->s[V30_SS], c->r[V30_SP]);
    c->r[V30_SP] += 2;
    return v;
}

/* ---- operands ---- */
static inline uint32_t v30_get8(const V30* c, uint32_t n) /* AL CL DL BL AH CH DH BH */
{
    return n & 4 ? c->r[n & 3] >> 8 : c->r[n & 3] & 0xFFu;
}
static inline void v30_set8(V30* c, uint32_t n, uint32_t v)
{
    uint16_t* r = &c->r[n & 3];
    *r = (uint16_t)(n & 4 ? (*r & 0xFFu) | (v & 0xFF) << 8 : (*r & 0xFF00u) | (v & 0xFF));
}
static inline uint32_t v30_segment(const V30* c, uint32_t usual) /* the interpreter: with the prefix */
{
    return c->s[c->over ? c->over - 1 : usual];
}
/* The interpreter's address of a memory operand; m: the byte that says which. */
static inline void v30_address(V30* c, uint32_t m, uint32_t* seg, uint32_t* off)
{
    const uint32_t mode = m >> 6, rm = m & 7;
    uint32_t at = 0;
    *seg = v30_segment(c, mode != 3 && (rm == 2 || rm == 3 || (rm == 6 && mode)) ? V30_SS : V30_DS);
    if (mode == 0 && rm == 6)
        at = v30_code16(c);
    else if (mode != 3)
    {
        if (rm < 4)
        {
            v30_idle(c, 1);
            at = (uint32_t)c->r[rm & 2 ? V30_BP : V30_BX] + c->r[rm & 1 ? V30_DI : V30_SI];
        }
        else
            at = c->r[rm == 4 ? V30_SI : rm == 5 ? V30_DI : rm == 6 ? V30_BP : V30_BX];
        if (mode == 1)
            at += (uint32_t)(int32_t)(int8_t)v30_code8(c);
        else if (mode == 2)
            at += v30_code16(c);
    }
    *off = at & 0xFFFF;
}
/* LEA, LES, LDS and far calls and jumps, told to use a register where only memory makes sense, make an
 * address out of two registers. */
static inline void v30_odd_address(const V30* c, uint32_t m, uint32_t over, uint32_t* seg, uint32_t* off)
{
    static const uint8_t two[8] = {V30_BX << 4 | V30_AX, V30_BX << 4 | V30_CX, V30_BP << 4 | V30_DX, V30_BP << 4 | V30_BX,
                                   V30_SP << 4 | V30_SI, V30_BP << 4 | V30_DI, V30_BP << 4 | V30_SI, V30_BX << 4 | V30_DI};
    const uint32_t rm = m & 7;
    if (m >> 6 != 3)
        return;
    *off = (uint32_t)(c->r[two[rm] >> 4] + c->r[two[rm] & 15]) & 0xFFFF;
    *seg = c->s[over ? over - 1 : rm == 2 || rm == 3 || rm == 6 ? V30_SS : V30_DS];
}
static inline uint32_t v30_rm8(V30* c, uint32_t m, uint32_t seg, uint32_t off)
{
    return m >> 6 == 3 ? v30_get8(c, m & 7) : v30_rd8(c, seg, off);
}
static inline uint32_t v30_rm16(V30* c, uint32_t m, uint32_t seg, uint32_t off)
{
    return m >> 6 == 3 ? c->r[m & 7] : v30_rd16(c, seg, off);
}
static inline void v30_set_rm8(V30* c, uint32_t m, uint32_t seg, uint32_t off, uint32_t v)
{
    if (m >> 6 == 3)
        v30_set8(c, m & 7, v);
    else
        v30_wr8(c, seg, off, v);
}
static inline void v30_set_rm16(V30* c, uint32_t m, uint32_t seg, uint32_t off, uint32_t v)
{
    if (m >> 6 == 3)
        c->r[m & 7] = (uint16_t)v;
    else
        v30_wr16(c, seg, off, v);
}

/* ---- arithmetic; bits is 8 or 16, values come in and go out without anything above them ---- */
#define V30_MASK(bits) ((1u << (bits)) - 1)
#define V30_TOP(v, bits) ((uint8_t)((v) >> ((bits) - 1) & 1))

static inline uint8_t v30_parity(uint32_t v) /* 1: an even number of ones in the lowest byte */
{
    v = (v ^ v >> 4) & 15;
    return (uint8_t)(0x9669u >> v & 1);
}
static inline uint32_t v30_szp(V30* c, uint32_t v, int bits)
{
    c->zf = v == 0;
    c->sf = V30_TOP(v, bits);
    c->pf = v30_parity(v);
    return v;
}
static inline uint32_t v30_logic(V30* c, uint32_t v, int bits)
{
    c->cf = c->of = c->af = 0;
    return v30_szp(c, v, bits);
}
static inline uint32_t v30_add(V30* c, uint32_t a, uint32_t b, uint32_t carry, int bits)
{
    uint32_t v = a + b + carry;
    c->cf = v >> bits != 0;
    v &= V30_MASK(bits);
    c->af = (a & 15) + (b & 15) + carry > 15;
    c->of = V30_TOP((v ^ a) & (v ^ b), bits);
    return v30_szp(c, v, bits);
}
static inline uint32_t v30_sub(V30* c, uint32_t a, uint32_t b, uint32_t borrow, int bits)
{
    uint32_t v = (a - b - borrow) & V30_MASK(bits);
    c->cf = a < b + borrow;
    c->af = (a & 15) < (b & 15) + borrow;
    c->of = V30_TOP((a ^ b) & (a ^ v), bits);
    return v30_szp(c, v, bits);
}
static inline uint32_t v30_inc(V30* c, uint32_t a, int bits)
{
    uint8_t cf = c->cf;
    a = v30_add(c, a, 1, 0, bits);
    c->cf = cf;
    return a;
}
static inline uint32_t v30_dec(V30* c, uint32_t a, int bits)
{
    uint8_t cf = c->cf;
    a = v30_sub(c, a, 1, 0, bits);
    c->cf = cf;
    return a;
}
/* n: ROL ROR RCL RCR SHL SHR (0) SAR; by: at most 31 */
static inline uint32_t v30_shift(V30* c, uint32_t n, uint32_t a, uint32_t by, int bits)
{
    const uint32_t b = (uint32_t)bits, mask = V30_MASK(bits);
    uint32_t v = a, s, wide;
    by &= 31;
    if (n < 2)
    {
        s = by & (b - 1);
        v = n == 0 ? a << s | a >> (b - s) : a >> s | a << (b - s);
        v &= mask;
        if (by)
            c->cf = n == 0 ? v & 1 : V30_TOP(v, bits);
    }
    else if (n < 4)
    {
        s = by % (b + 1); /* the carry is one more bit of the ring */
        wide = a | (uint32_t)c->cf << b;
        if (s)
            wide = n == 2 ? wide << s | wide >> (b + 1 - s) : wide >> s | wide << (b + 1 - s);
        v = wide & mask;
        c->cf = wide >> b & 1;
    }
    else if (n == 6)
        return 0; /* no flag changes */
    else
    {
        const uint8_t cf = c->cf;
        const int32_t sign = bits == 8 ? (int8_t)a : (int16_t)a;
        v = n == 4 ? a << by : n == 5 ? a >> by : (uint32_t)(sign >> by);
        s = !by ? cf : n == 4 ? v >> b & 1 : n == 5 ? a >> (by - 1) & 1 : (uint32_t)(sign >> (by - 1)) & 1;
        v = v30_logic(c, v & mask, bits);
        c->cf = (uint8_t)s;
    }
    c->of = n == 0 || n == 2 || n == 4 ? V30_TOP(v, bits) ^ c->cf : V30_TOP(v ^ v << 1, bits);
    return v;
}

static inline void v30_mul_flags(V30* c, uint8_t over, uint8_t zero)
{
    c->cf = c->of = c->mul_of = over;
    c->af = c->pf = c->sf = 0;
    c->zf = zero;
}
static inline uint32_t v30_mulu(V30* c, uint32_t a, uint32_t b, int bits)
{
    const uint32_t v = a * b;
    v30_mul_flags(c, v > V30_MASK(bits), c->color);
    return v;
}
static inline uint32_t v30_muls(V30* c, uint32_t a, uint32_t b, int bits)
{
    const int32_t v = bits == 8 ? (int32_t)(int8_t)a * (int8_t)b : (int32_t)(int16_t)a * (int16_t)b;
    v30_mul_flags(c, v != (bits == 8 ? (int32_t)(int8_t)v : (int32_t)(int16_t)v), 1);
    return (uint32_t)v;
}
/* The divisions set AX (and DX) themselves; 1: no result, interrupt 0 follows. */
static inline int v30_divu(V30* c, uint32_t b, int bits)
{
    const uint32_t a = bits == 8 ? c->r[V30_AX] : (uint32_t)c->r[V30_DX] << 16 | c->r[V30_AX];
    const uint32_t mask = V30_MASK(bits), low = (uint32_t)bits - 2;
    uint32_t q, rest;
    v30_idle(c, 11);
    c->af = c->pf = c->sf = 0;
    c->cf = c->of = bits == 8 ? c->mul_of : 0;
    if (b == 0)
    {
        c->zf = (a >> low & mask) == 0;
        return 1;
    }
    v30_idle(c, bits == 8 ? 3 : 11);
    q = a / b, rest = a % b;
    if (q > mask)
    {
        const uint32_t field = (bits == 8 ? 0xFFC0u : 0xFFFFC000u), less = mask + 1 - b;
        c->zf = ((a + (less << low)) & field) == 0 || ((a + ((less * 3) << low)) & field) == 0;
        return 1;
    }
    if (bits == 8)
        c->r[V30_AX] = (uint16_t)(rest << 8 | q);
    else
        c->r[V30_AX] = (uint16_t)q, c->r[V30_DX] = (uint16_t)rest;
    c->zf = rest == 0 && (q & 1);
    return 0;
}
static inline int v30_divs(V30* c, uint32_t b, int bits)
{
    int32_t a, by, q, rest;
    v30_idle(c, 14);
    c->af = 0;
    if (bits == 16)
    {
        c->cf = c->of = c->pf = c->sf = 0;
        if (c->r[V30_DX] == 0x8000 && c->r[V30_AX] == 0 && b == 0) /* the one division by zero that has a result */
        {
            c->r[V30_AX] = 0x8001, c->r[V30_DX] = 0;
            c->zf = 1;
            return 0;
        }
        a = (int32_t)((uint32_t)c->r[V30_DX] << 16 | c->r[V30_AX]);
        by = (int16_t)b;
    }
    else
    {
        c->cf = c->of = c->mul_of;
        if (c->r[V30_AX] == 0x8000 && b == 0)
        {
            c->r[V30_AX] = 0x81;
            c->zf = c->cf = c->of = 0, c->pf = c->sf = 1;
            return 0;
        }
        a = (int16_t)c->r[V30_AX];
        by = (int8_t)b;
    }
    c->pf = c->sf = 0; /* stays so when there is no result */
    if (by == 0)
        return 1;
    v30_idle(c, bits == 8 ? 2 : 9);
    if (by == -1)
    {
        if (a < -(int32_t)(V30_MASK(bits) >> 1) || a > (int32_t)(V30_MASK(bits) >> 1))
            return 1;
        q = -a, rest = 0;
    }
    else
        q = a / by, rest = a % by;
    if (q > (int32_t)(V30_MASK(bits) >> 1) || q < -(int32_t)(V30_MASK(bits) >> 1))
        return 1;
    if (bits == 16)
    {
        c->r[V30_AX] = (uint16_t)q, c->r[V30_DX] = (uint16_t)rest;
        c->zf = rest == 0 && (q & 1);
    }
    else
    {
        c->r[V30_AX] = (uint16_t)(((uint32_t)rest & 0xFF) << 8 | ((uint32_t)q & 0xFF));
        v30_szp(c, (uint32_t)q & 0xFF, 8);
        c->cf = c->of = 0;
    }
    return 0;
}

/* AAA, AAS: down is 1 for the second */
static inline void v30_ascii(V30* c, int down)
{
    uint32_t al = c->r[V30_AX] & 0xFF, ah = c->r[V30_AX] >> 8;
    const uint8_t fix = (al & 15) > 9 || c->af;
    if (fix)
        al += down ? 0u - 6 : 6, ah += down ? 0u - 1 : 1;
    c->of = 0, c->pf = 1;
    c->af = c->cf = c->zf = fix, c->sf = !fix;
    c->r[V30_AX] = (uint16_t)((ah & 0xFF) << 8 | (al & 15));
}
/* DAA, DAS */
static inline void v30_decimal(V30* c, int down)
{
    const uint32_t was = c->r[V30_AX] & 0xFF;
    uint32_t al = was, before;
    c->of = 0;
    if ((al & 15) > 9 || c->af)
    {
        before = al, al = (down ? al - 6 : al + 6) & 0xFF;
        c->af = 1;
        c->of = V30_TOP((al ^ before) & ((down ? before : al) ^ 6), 8);
    }
    if (was > 0x99 || c->cf)
    {
        before = al, al = (down ? al - 0x60 : al + 0x60) & 0xFF;
        c->cf = 1;
        c->of |= V30_TOP((al ^ before) & ((down ? before : al) ^ 0x60), 8);
    }
    c->r[V30_AX] = (uint16_t)((c->r[V30_AX] & 0xFF00) | v30_szp(c, al, 8));
}
static inline int v30_aam(V30* c, uint32_t by)
{
    const uint32_t al = c->r[V30_AX] & 0xFF;
    c->af = 0;
    if (by == 0)
    {
        c->pf = c->sf = 0;
        c->zf = al <= 0x3F;
        c->cf = c->of = c->mul_of;
        return 1;
    }
    v30_idle(c, 4);
    c->cf = c->of = 0;
    c->r[V30_AX] = (uint16_t)(al / by << 8 | v30_szp(c, al % by, 8));
    return 0;
}

/* ---- flags as a whole, interrupts ---- */
static inline void v30_quiet(V30* c, int trap_too) /* the next instruction runs before any interrupt */
{
    c->quiet_irq = c->cycles;
    if (trap_too)
        c->quiet_trap = c->cycles;
}
static inline void v30_load_flags(V30* c, uint32_t v)
{
    const uint8_t intf = c->intf, tf = c->tf;
    v30_put_flags(c, v);
    if ((!intf && c->intf) || (!tf && c->tf))
        v30_quiet(c, !tf && c->tf);
}
static inline void v30_far(V30* c, uint32_t seg, uint32_t off)
{
    c->s[V30_CS] = (uint16_t)seg;
    c->ip = (uint16_t)off;
    v30_flush(c);
}
static inline void v30_interrupt(V30* c, uint32_t vector) /* comes back to c->ip */
{
    uint32_t off, seg;
    v30_idle(c, 30);
    v30_push(c, v30_get_flags(c));
    v30_push(c, c->s[V30_CS]);
    v30_push(c, c->ip);
    off = v30_rd16(c, 0, vector << 2);
    seg = v30_rd16(c, 0, (vector << 2) + 2);
    c->intf = c->tf = 0, c->md = 1;
    c->repeating = c->rep = c->over = c->prefixes = 0;
    v30_far(c, seg, off);
}
static inline void v30_enter(V30* c, uint32_t seg, uint32_t room, uint32_t depth)
{
    uint32_t frame, i;
    v30_push(c, c->r[V30_BP]);
    frame = c->r[V30_SP];
    if (depth)
    {
        for (i = 1; i < depth; i++)
        {
            v30_idle(c, 2);
            c->r[V30_BP] -= 2;
            v30_push(c, v30_rd16(c, seg, c->r[V30_BP]));
        }
        v30_push(c, frame);
    }
    c->r[V30_BP] = (uint16_t)frame;
    c->r[V30_SP] = (uint16_t)(c->r[V30_SP] - room);
}

/* ---- string instructions: one round. seg: where SI reads. Returns 1 when another round follows. ---- */
enum { V30_MOVS, V30_STOS, V30_LODS, V30_CMPS, V30_SCAS, V30_INS, V30_OUTS };

static inline int v30_string(V30* c, int what, uint32_t seg, uint32_t rep, int bits)
{
    static const uint8_t alone[7] = {3, 2, 2, 4, 3, 3, 3}, repeated[7] = {5, 5, 5, 8, 8, 4, 4};
    const uint16_t step = (uint16_t)(c->df ? -(bits >> 3) : bits >> 3);
    uint32_t v = 0;
    if (rep && !c->repeating)
        v30_idle(c, 5); /* the first round */
    c->repeating = 0;
    if (rep && c->r[V30_CX] == 0)
        return 0;
    v30_idle(c, rep ? repeated[what] : alone[what]);
#define V30_RD(s, o) (bits == 8 ? v30_rd8(c, s, o) : v30_rd16(c, s, o))
    if (what == V30_MOVS || what == V30_LODS || what == V30_CMPS || what == V30_OUTS)
        v = V30_RD(seg, c->r[V30_SI]);
    else if (what == V30_INS)
        v = bits == 8 ? v30_in8(c, c->r[V30_DX]) : v30_in16(c, c->r[V30_DX]);
    else
        v = c->r[V30_AX] & V30_MASK(bits);
    if (what == V30_CMPS || what == V30_SCAS)
        v30_sub(c, v, V30_RD(c->s[V30_ES], c->r[V30_DI]), 0, bits);
    else if (what == V30_LODS)
        c->r[V30_AX] = (uint16_t)(bits == 8 ? (c->r[V30_AX] & 0xFF00u) | v : v);
    else if (what == V30_OUTS)
        bits == 8 ? v30_out8(c, c->r[V30_DX], v) : v30_out16(c, c->r[V30_DX], v);
    else if (bits == 8)
        v30_wr8(c, c->s[V30_ES], c->r[V30_DI], v);
    else
        v30_wr16(c, c->s[V30_ES], c->r[V30_DI], v);
#undef V30_RD
    if (what == V30_MOVS || what == V30_LODS || what == V30_CMPS || what == V30_OUTS)
        c->r[V30_SI] = (uint16_t)(c->r[V30_SI] + step);
    if (what != V30_LODS && what != V30_OUTS)
        c->r[V30_DI] = (uint16_t)(c->r[V30_DI] + step);
    if (!rep || --c->r[V30_CX] == 0)
        return 0;
    if ((what == V30_CMPS || what == V30_SCAS) && c->zf != (rep == 2))
        return 0;
    {
        static const uint8_t opcode[7] = {0xA4, 0xAA, 0xAC, 0xA6, 0xAE, 0x6C, 0x6E}; /* MOVS STOS LODS CMPS SCAS INS OUTS, 8 bits */
        v30_refetch(c, opcode[what] | (bits == 16));
    }
    c->repeating = 1;
    return 1;
}

#endif
