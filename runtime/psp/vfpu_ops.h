// Copyright (c) 2012- PPSSPP Project.
// SPDX-License-Identifier: GPL-2.0-or-later
// Modified for RecompArch (2026-12; used here under GPL-3.0-or-later): what one lane of each PSP
// vector (VFPU) instruction computes, adapted from PPSSPP's Core/MIPS/InterpreterVFPU.cpp and the
// vfpu_mul / vfpu_div of Core/MIPS/MIPSVFPUUtils.cpp (commit 161d8cfd7f0f7b5327a786b1db1f9cd28ab36866).
// Changed: one small function per operation on float BITS, no processor state, no C library.
//
// The code tools/mips/vfpu.py generates calls these. That file picks the registers and applies
// the prefixes while generating; here is only the arithmetic.
//
// Two ways to calculate:
//  - default: as the PSP does it. Every NaN the unit makes is 7F800001 or FF800001, and numbers too
//    small for a normal float count as zero going in and coming out. These rules are what PPSSPP's
//    authors measured on a PSP (its docs/cpu-equivalence.md, items 3 and 6), and they give the same
//    bits on every PC and phone, which plain float arithmetic doesn't.
//  - VFPU_LIKE_BASE: exactly as PPSSPP's interpreter calculates today (plain host floats), for tests
//    that compare the two step by step.
#pragma once
#include <stdint.h>

#include "psp/vfpu_math.h"

#if defined(_MSC_VER) && !defined(__clang__)
#include <string.h>
#define VF_COPY(d, s) memcpy(d, s, 4)
#else
#define VF_COPY(d, s) __builtin_memcpy(d, s, 4)
#endif

static inline float vf_float(uint32_t u) { float f; VF_COPY(&f, &u); return f; }
static inline uint32_t vf_bits(float f) { uint32_t u; VF_COPY(&u, &f); return u; }
static inline uint32_t vf_is_nan(uint32_t u) { return (u & 0x7FFFFFFFu) > 0x7F800000u; }

// Numbers below the smallest normal float become a zero of the same sign
static inline uint32_t vf_flush(uint32_t u) { return (u & 0x7F800000u) ? u : (u & 0x80000000u); }

#ifdef VFPU_LIKE_BASE
static inline uint32_t vf_add(uint32_t a, uint32_t b) { return vf_bits(vf_float(a) + vf_float(b)); }
static inline uint32_t vf_sub(uint32_t a, uint32_t b) { return vf_bits(vf_float(a) - vf_float(b)); }
static inline uint32_t vf_mul(uint32_t a, uint32_t b) { return vf_bits(vf_float(a) * vf_float(b)); }
static inline uint32_t vf_div(uint32_t a, uint32_t b) { return vf_bits(vf_float(a) / vf_float(b)); }
// vocp's sum: a NaN comes out positive with its payload
static inline uint32_t vf_ocp(uint32_t t, uint32_t s) { return vf_is_nan(s) ? (s & 0x7FFFFFFFu) : vf_add(t, s); }
static inline uint32_t vf_f2i_in(uint32_t s) { return s; }
#else
static inline uint32_t vf_add(uint32_t a, uint32_t b)
{
    const uint32_t r = vf_bits(vf_float(vf_flush(a)) + vf_float(vf_flush(b)));
    return vf_is_nan(r) ? 0x7F800001u : vf_flush(r);
}
static inline uint32_t vf_sub(uint32_t a, uint32_t b)
{
    const uint32_t r = vf_bits(vf_float(vf_flush(a)) - vf_float(vf_flush(b)));
    return vf_is_nan(r) ? 0x7F800001u : vf_flush(r);
}
// A result just under the smallest normal float can round up to it; the VFPU looks before it
// rounds, so those near misses (and only those) need the exact value (PPSSPP's vfpu_mul).
static inline uint32_t vf_muldiv_end(uint32_t r, uint32_t signs, double exact)
{
    if (vf_is_nan(r)) return (signs & 0x80000000u) | 0x7F800001u;
    if ((r & 0x7FFFFFFFu) <= 0x00800000u)
    {
        const double size = exact < 0 ? -exact : exact;
        if (size < 1.1754943157898259e-38) r &= 0x80000000u;   // the smallest normal float less a quarter step
    }
    return r;
}
static inline uint32_t vf_mul(uint32_t a, uint32_t b)
{
    const float x = vf_float(vf_flush(a)), y = vf_float(vf_flush(b));
    const float z = x * y;
    return vf_muldiv_end(vf_bits(z), a ^ b, (double)x * (double)y);
}
static inline uint32_t vf_div(uint32_t a, uint32_t b)
{
    const float x = vf_float(vf_flush(a)), y = vf_float(vf_flush(b));
    const float z = x / y;
    return vf_muldiv_end(vf_bits(z), a ^ b, (double)x / (double)y);
}
static inline uint32_t vf_ocp(uint32_t t, uint32_t s) { return vf_add(t, s); }
static inline uint32_t vf_f2i_in(uint32_t s) { return vf_flush(s); }
#endif

// The D prefix's two clamps (a NaN stays; -0 becomes +0 in the first). vsat0 / vsat1 are the same.
static inline uint32_t vf_sat01(uint32_t v)
{
    const float f = vf_float(v);
    return f >= 1.0f ? 0x3F800000u : (f <= 0.0f ? 0u : v);
}
static inline uint32_t vf_sat11(uint32_t v)
{
    const float f = vf_float(v);
    return f >= 1.0f ? 0x3F800000u : (f <= -1.0f ? 0xBF800000u : v);
}

// The order vmin, vmax and the sorts use: zeros and denormals are all equal, infinities and NaNs are
// just larger numbers. On a tie the second operand wins, and the bits stay as they are.
static inline int32_t vf_order(uint32_t x)
{
    if ((x & 0x7F800000u) == 0) return 0;
    return (int32_t)(x ^ ((uint32_t)((int32_t)x >> 31) >> 1));
}
static inline uint32_t vf_min(uint32_t a, uint32_t b) { return vf_order(a) < vf_order(b) ? a : b; }
static inline uint32_t vf_max(uint32_t a, uint32_t b) { return vf_order(a) > vf_order(b) ? a : b; }
static inline uint32_t vf_sge(uint32_t s, uint32_t t) { return vf_float(s) >= vf_float(t) ? 0x3F800000u : 0u; }
static inline uint32_t vf_slt(uint32_t s, uint32_t t) { return vf_float(s) < vf_float(t) ? 0x3F800000u : 0u; }

// -1, 0 or 1 as a float: the sign of s - t. A NaN's sign counts; a denormal difference is zero.
static inline uint32_t vf_sgn(uint32_t s, uint32_t t)
{
    const uint32_t d = vf_is_nan(s) ? s : (vf_is_nan(t) ? t : vf_bits(vf_float(s) - vf_float(t)));
    if ((d & 0x7F800000u) == 0) return 0;
    return (d & 0x80000000u) ? 0xBF800000u : 0x3F800000u;
}
static inline uint32_t vf_scmp(uint32_t s, uint32_t t)
{
    const float a = vf_float(s) - vf_float(t);
    int32_t order;
    if (a != a)   // infinities and NaNs as larger numbers
    {
        const uint32_t sm = s & 0x7FFFFFFFu, tm = t & 0x7FFFFFFFu;
        const int32_t b = (int32_t)(((s >> 31) ? 0u - sm : sm) - ((t >> 31) ? 0u - tm : tm));
        order = (b > 0) - (b < 0);
    }
    else
        order = (a > 0.0f) - (a < 0.0f);
    return order > 0 ? 0x3F800000u : (order < 0 ? 0xBF800000u : 0u);
}

// vcmp's sixteen questions, 0 or 1 (cond is always a constant)
static inline uint32_t vf_cond(uint32_t cond, uint32_t sb, uint32_t tb)
{
    const float s = vf_float(sb), t = vf_float(tb);
    const uint32_t inf = (sb & 0x7FFFFFFFu) == 0x7F800000u, nan = vf_is_nan(sb);
    switch (cond & 15)
    {
    case 0: return 0;          // FL
    case 1: return s == t;     // EQ
    case 2: return s < t;      // LT
    case 3: return s <= t;     // LE
    case 4: return 1;          // TR
    case 5: return s != t;     // NE
    case 6: return s >= t;     // GE
    case 7: return s > t;      // GT
    case 8: return s == 0.0f;  // EZ
    case 9: return nan;        // EN
    case 10: return inf;       // EI
    case 11: return nan | inf; // ES
    case 12: return s != 0.0f; // NZ
    case 13: return !nan;      // NN
    case 14: return !inf;      // NI
    default: return !(nan | inf); // NS
    }
}

// Float to integer, scaled by 2^imm. how: 0 nearest (ties to even), 1 towards zero, 2 up, 3 down
static inline uint32_t vf_f2i(uint32_t how, uint32_t bits, uint32_t imm)
{
    const uint32_t s = vf_f2i_in(bits);
    if (vf_is_nan(s)) return 0x7FFFFFFFu;
    const float scaled = vf_float(s) * (float)(1u << imm);
    const double v = scaled;
    if (v > 2147483647.0) return 0x7FFFFFFFu;
    if (v <= -2147483648.0) return 0x80000000u;
    const int64_t cut = (int64_t)v;                      // towards zero
    const int64_t down = (double)cut > v ? cut - 1 : cut;
    const double left = v - (double)down;                // 0 <= left < 1
    int64_t r;
    switch (how)
    {
    case 0: r = (left > 0.5 || (left == 0.5 && (down & 1))) ? down + 1 : down; break;
    case 1: r = cut; break;
    case 2: r = left > 0.0 ? down + 1 : down; break;
    default: r = down; break;
    }
    return (uint32_t)(int32_t)r;
}
static inline uint32_t vf_i2f(uint32_t s, uint32_t imm)
{
    const float whole = (float)(int32_t)s;
    return vf_bits(whole * (1.0f / (float)(1u << imm)));
}

// The exponent instructions
static inline uint32_t vf_lgb(uint32_t s)   // the exponent as a float
{
    const uint32_t e = (s >> 23) & 0xFF;
    if (e == 0xFF) return s;
    if (e == 0) return 0xFF800000u;
    return vf_bits((float)((int32_t)e - 127));
}
static inline uint32_t vf_wbn(uint32_t s, uint32_t e)   // shift the mantissa as if the exponent were e
{
    const uint32_t old = (s >> 23) & 0xFF;
    uint32_t m = (s & 0x007FFFFFu) | 0x00800000u;
    if (old == 0xFF || old == 0) return s | (e << 23);
    if (e > old) m >>= (e - old) & 15;
    else m <<= (old - e) & 15;
    return (s & 0x80000000u) | (m & 0x007FFFFFu) | (e << 23);
}
static inline uint32_t vf_sbn(uint32_t s, uint32_t t)   // set the exponent to the integer t
{
    const uint32_t old = s & 0x7F800000u;
    if (old == 0 || old == 0x7F800000u) return s;
    return (s & 0x807FFFFFu) | (((127u + t) & 0xFF) << 23);
}
static inline uint32_t vf_sbz(uint32_t s)   // set the exponent to 0 (1.0 <= result < 2.0)
{
    if (vf_is_nan(s) || (s & 0x7F800000u) == 0) return s;
    return 0x3F800000u | (s & 0x007FFFFFu);
}

// Packing and unpacking integers and colours
static inline uint32_t vf_uc2i(uint32_t v, uint32_t i) { return (((v >> (8 * i)) & 0xFF) * 0x01010101u) >> 1; }
static inline uint32_t vf_c2i(uint32_t v, uint32_t i) { return ((v >> (8 * i)) & 0xFF) << 24; }
static inline uint32_t vf_us2i(uint32_t v, uint32_t i) { return (((v >> (16 * i)) & 0xFFFF) << 16) >> 1; }
static inline uint32_t vf_s2i(uint32_t v, uint32_t i) { return ((v >> (16 * i)) & 0xFFFF) << 16; }
static inline uint32_t vf_i2uc(uint32_t v) { return (v >> 31) ? 0 : v >> 23; }
static inline uint32_t vf_i2us(uint32_t v) { return (v >> 31) ? 0 : v >> 15; }
static inline uint32_t vf_4444(uint32_t c)
{
    return ((c >> 28) << 12) | (((c >> 20) & 15) << 8) | (((c >> 12) & 15) << 4) | ((c >> 4) & 15);
}
static inline uint32_t vf_5551(uint32_t c)
{
    return ((c >> 31) << 15) | (((c >> 19) & 31) << 10) | (((c >> 11) & 31) << 5) | ((c >> 3) & 31);
}
static inline uint32_t vf_5650(uint32_t c)
{
    return (((c >> 19) & 31) << 11) | (((c >> 10) & 63) << 5) | ((c >> 3) & 31);
}
