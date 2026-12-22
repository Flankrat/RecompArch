/* SPDX-License-Identifier: MIT */
/* vr4300_ops.h: what each of the VR4300's whole-number instructions does, one small function per instruction
 * whose result needs more than an obvious line of C. Compiled code and the interpreter call the same functions,
 * so they can't disagree. Values are 64-bit register contents.
 *
 * Three kinds:
 *   n64_x(a, b)            returns the result
 *   n64_x(s, a, b, &out)   may cause an exception: returns 1 then, and `out` is unchanged
 *   n64_x(s, a, b)         writes hi and lo, or decides on a trap (returns 1)
 *
 * Results where the processor's manual says "undefined" (32-bit arithmetic on registers that don't hold a
 * sign-extended 32-bit number, division by zero) follow what ares found on the console (ISC licence, see
 * LICENSE-ares; ares/n64/cpu/interpreter-ipu.cpp, commit 99a40a48). No code was copied. */
#ifndef RECOMPARCH_N64_VR4300_OPS_H
#define RECOMPARCH_N64_VR4300_OPS_H
#include "vr4300.h"

#define N64_SX32(v) ((uint64_t)(int64_t)(int32_t)(uint32_t)(v))

/* ---- 32-bit ---- */
N64_INLINE uint64_t n64_addu(uint64_t a, uint64_t b) { return N64_SX32((uint32_t)a + (uint32_t)b); }
N64_INLINE uint64_t n64_subu(uint64_t a, uint64_t b) { return N64_SX32((uint32_t)a - (uint32_t)b); }
N64_INLINE uint64_t n64_sll(uint64_t v, uint32_t n) { return N64_SX32((uint32_t)v << (n & 31)); }
N64_INLINE uint64_t n64_srl(uint64_t v, uint32_t n) { return N64_SX32((uint32_t)v >> (n & 31)); }
/* the console shifts the whole 64-bit register here and keeps the low half */
N64_INLINE uint64_t n64_sra(uint64_t v, uint32_t n) { return N64_SX32((int64_t)v >> (n & 31)); }
N64_INLINE uint64_t n64_slt(uint64_t a, uint64_t b) { return (int64_t)a < (int64_t)b; }
N64_INLINE uint64_t n64_sltu(uint64_t a, uint64_t b) { return a < b; }
N64_INLINE int n64_add(N64Cpu* s, uint64_t a, uint64_t b, uint64_t* out)
{
    int32_t sum;
    if (__builtin_add_overflow((int32_t)a, (int32_t)b, &sum)) return n64_fault(s, N64_EXC_OVERFLOW);
    *out = N64_SX32(sum);
    return 0;
}
N64_INLINE int n64_sub(N64Cpu* s, uint64_t a, uint64_t b, uint64_t* out)
{
    int32_t d;
    if (__builtin_sub_overflow((int32_t)a, (int32_t)b, &d)) return n64_fault(s, N64_EXC_OVERFLOW);
    *out = N64_SX32(d);
    return 0;
}
N64_INLINE void n64_mult(N64Cpu* s, uint64_t a, uint64_t b)
{
    /* the multiplier takes 64 bits of one side and 35 of the other */
    uint64_t p = a * (uint64_t)((int64_t)(b << 29) >> 29);
    s->lo = N64_SX32(p);
    s->hi = N64_SX32(p >> 32);
}
N64_INLINE void n64_multu(N64Cpu* s, uint64_t a, uint64_t b)
{
    uint64_t p = (uint64_t)(uint32_t)a * (uint32_t)b;
    s->lo = N64_SX32(p);
    s->hi = N64_SX32(p >> 32);
}
N64_INLINE void n64_div(N64Cpu* s, uint64_t a, uint64_t b)
{
    int64_t n = (int32_t)a, d = (int64_t)b;
    if (d == 0) { s->lo = n < 0 ? 1 : ~0ull; s->hi = (uint64_t)n; return; }
    s->lo = N64_SX32(n / d);   /* n is 32 bits, so no quotient is too big for 64 */
    s->hi = N64_SX32(n % d);
}
N64_INLINE void n64_divu(N64Cpu* s, uint64_t a, uint64_t b)
{
    uint32_t n = (uint32_t)a, d = (uint32_t)b;
    if (d == 0) { s->lo = ~0ull; s->hi = N64_SX32(n); return; }
    s->lo = N64_SX32(n / d);
    s->hi = N64_SX32(n % d);
}

/* ---- 64-bit ---- */
N64_INLINE uint64_t n64_dsra(uint64_t v, uint32_t n) { return (uint64_t)((int64_t)v >> (n & 63)); }
N64_INLINE int n64_dadd(N64Cpu* s, uint64_t a, uint64_t b, uint64_t* out)
{
    int64_t sum;
    if (__builtin_add_overflow((int64_t)a, (int64_t)b, &sum)) return n64_fault(s, N64_EXC_OVERFLOW);
    *out = (uint64_t)sum;
    return 0;
}
N64_INLINE int n64_dsub(N64Cpu* s, uint64_t a, uint64_t b, uint64_t* out)
{
    int64_t d;
    if (__builtin_sub_overflow((int64_t)a, (int64_t)b, &d)) return n64_fault(s, N64_EXC_OVERFLOW);
    *out = (uint64_t)d;
    return 0;
}
/* 64 x 64 -> 128 by halves: the compiler's own 128-bit type would need its library for division, and this is
 * the same on every host. */
N64_INLINE void n64_dmultu(N64Cpu* s, uint64_t a, uint64_t b)
{
    uint64_t al = (uint32_t)a, ah = a >> 32, bl = (uint32_t)b, bh = b >> 32;
    uint64_t ll = al * bl, lh = al * bh, hl = ah * bl, hh = ah * bh;
    uint64_t mid = (ll >> 32) + (uint32_t)lh + (uint32_t)hl;
    s->lo = mid << 32 | (uint32_t)ll;
    s->hi = hh + (lh >> 32) + (hl >> 32) + (mid >> 32);
}
N64_INLINE void n64_dmult(N64Cpu* s, uint64_t a, uint64_t b)
{
    n64_dmultu(s, a, b);
    if ((int64_t)a < 0) s->hi -= b;
    if ((int64_t)b < 0) s->hi -= a;
}
N64_INLINE void n64_ddiv(N64Cpu* s, uint64_t a, uint64_t b)
{
    int64_t n = (int64_t)a, d = (int64_t)b;
    if (d == 0) { s->lo = n < 0 ? 1 : ~0ull; s->hi = a; }
    else if (d == -1) { s->lo = 0 - a; s->hi = 0; }   /* the host would trap on the smallest number / -1 */
    else { s->lo = (uint64_t)(n / d); s->hi = (uint64_t)(n % d); }
}
N64_INLINE void n64_ddivu(N64Cpu* s, uint64_t a, uint64_t b)
{
    if (b == 0) { s->lo = ~0ull; s->hi = a; }
    else { s->lo = a / b; s->hi = a % b; }
}

/* ---- unaligned loads and stores (big-endian) ---- */
/* The "left" one moves the bytes from the address up to the end of its word into the register's high end, the
 * "right" one the bytes from the start of the word up to the address into its low end. */
N64_INLINE int n64_lwl(N64Cpu* s, uint64_t va, uint64_t old, uint64_t* out)
{
    uint64_t w;
    uint32_t sh = (uint32_t)(va & 3) * 8;
    if (n64_lwu(s, va & ~3ull, &w)) return 1;
    *out = N64_SX32((uint32_t)w << sh | ((uint32_t)old & ((1u << sh) - 1)));
    return 0;
}
N64_INLINE int n64_lwr(N64Cpu* s, uint64_t va, uint64_t old, uint64_t* out)
{
    uint64_t w;
    uint32_t sh = (3 - (uint32_t)(va & 3)) * 8;
    if (n64_lwu(s, va & ~3ull, &w)) return 1;
    if (sh == 0) *out = N64_SX32(w);
    else *out = (old & ~(uint64_t)(0xFFFFFFFFu >> sh)) | (uint32_t)w >> sh;   /* the upper half stays */
    return 0;
}
N64_INLINE int n64_ldl(N64Cpu* s, uint64_t va, uint64_t old, uint64_t* out)
{
    uint64_t w;
    uint32_t sh = (uint32_t)(va & 7) * 8;
    if (n64_ld(s, va & ~7ull, &w)) return 1;
    *out = w << sh | (old & ((1ull << sh) - 1));
    return 0;
}
N64_INLINE int n64_ldr(N64Cpu* s, uint64_t va, uint64_t old, uint64_t* out)
{
    uint64_t w;
    uint32_t sh = (7 - (uint32_t)(va & 7)) * 8;
    if (n64_ld(s, va & ~7ull, &w)) return 1;
    *out = sh ? (old & ~(~0ull >> sh)) | w >> sh : w;
    return 0;
}
/* Stores, byte by byte, the addressed byte first. All bytes lie in one word, so either all of them fault or none. */
N64_INLINE int n64_swl_bytes(N64Cpu* s, uint64_t va, uint64_t last, uint64_t v, uint32_t top)
{
    for (; va <= last; va++, top -= 8)
        if (n64_sb(s, va, v >> top)) return 1;
    return 0;
}
N64_INLINE int n64_swr_bytes(N64Cpu* s, uint64_t va, uint32_t count, uint64_t v)
{
    for (; count; count--, va--, v >>= 8)
        if (n64_sb(s, va, v)) return 1;
    return 0;
}
N64_INLINE int n64_swl(N64Cpu* s, uint64_t va, uint64_t v) { return n64_swl_bytes(s, va, va | 3, v, 24); }
N64_INLINE int n64_sdl(N64Cpu* s, uint64_t va, uint64_t v) { return n64_swl_bytes(s, va, va | 7, v, 56); }
N64_INLINE int n64_swr(N64Cpu* s, uint64_t va, uint64_t v) { return n64_swr_bytes(s, va, (uint32_t)(va & 3) + 1, v); }
N64_INLINE int n64_sdr(N64Cpu* s, uint64_t va, uint64_t v) { return n64_swr_bytes(s, va, (uint32_t)(va & 7) + 1, v); }

/* ---- load linked, store conditional ---- */
N64_INLINE int n64_ll(N64Cpu* s, uint64_t va, uint64_t* out)
{
    if (n64_lw(s, va, out)) return 1;
    s->llbit = 1;
    return 0;
}
N64_INLINE int n64_lld(N64Cpu* s, uint64_t va, uint64_t* out)
{
    if (n64_ld(s, va, out)) return 1;
    s->llbit = 1;
    return 0;
}
N64_INLINE int n64_sc(N64Cpu* s, uint64_t va, uint64_t v, uint64_t* out)
{
    if (s->llbit && n64_sw(s, va, v)) return 1;
    *out = s->llbit;
    return 0;
}
N64_INLINE int n64_scd(N64Cpu* s, uint64_t va, uint64_t v, uint64_t* out)
{
    if (s->llbit && n64_sd(s, va, v)) return 1;
    *out = s->llbit;
    return 0;
}

/* ---- system control ---- */
N64_INLINE uint64_t n64_mfc0(N64Cpu* s, int reg)
{
    switch (reg)
    {
    case 8: return s->bad_vaddr;
    case 12: return N64_SX32(s->status);
    case 13: return N64_SX32(s->cause);
    case 14: return s->epc;
    case 30: return s->error_epc;
    default: return s->bus->cop0_read(s, reg);
    }
}
/* Status and Cause can let an interrupt in: compiled code ends its block after this instruction. */
N64_INLINE void n64_mtc0(N64Cpu* s, int reg, uint64_t v)
{
    switch (reg)
    {
    case 8: break;                                                              /* read only */
    case 12: s->status = (uint32_t)v; break;
    case 13: s->cause = (s->cause & ~0x300u) | ((uint32_t)v & 0x300u); break;   /* the two software interrupts */
    case 14: s->epc = v; break;
    case 30: s->error_epc = v; break;
    default: s->bus->cop0_write(s, reg, v); break;
    }
    s->stop = 1;
}

#endif
