// SPDX-License-Identifier: GPL-3.0-or-later
// The PSP's float unit (single precision only) on float BITS, for the code tools/mips/allegrex.py
// writes. Written for RecompArch. What a PSP does where PCs differ is taken from the notes and tests
// of PPSSPP's authors (docs/cpu-equivalence.md items 2, 6 and 11, Core/MIPS/Interpreter.cpp; commit 161d8cf):
//  - a NaN made from ordinary numbers is 7FC00000; a NaN that came in goes on, the first one first;
//  - with the flush bit set, results too small for a normal float become zero, looked at before they
//    are rounded, but small inputs count as they are, and x + 0 is x.
//
// `mode` is the control register's rounding mode (bits 0-1: nearest, towards zero, up, down) and its
// flush bit (24). Nearly every game leaves it at 0, and then an operation is one PC instruction. The
// PC's own rounding mode is never touched: the other modes are worked out here, from the nearest
// result and which side of it the exact one lies on. So no thread, library or vector instruction can
// be caught in a mode that wasn't meant for it, and every PC and phone gives the same bits.
#pragma once
#include <stdint.h>

#if defined(_MSC_VER) && !defined(__clang__)
#include <math.h>
#include <string.h>
#define FP_COPY(d, s, n) memcpy(d, s, n)
#define FP_SQRT(x) sqrtf(x)
#else
#define FP_COPY(d, s, n) __builtin_memcpy(d, s, n)
#if defined(__clang__)
#define FP_SQRT(x) __builtin_elementwise_sqrt(x)   // (the instruction itself, never a library call)
#else
#define FP_SQRT(x) __builtin_sqrtf(x)
#endif
#endif

#define FP_MODE 0x01000003u
#define FP_FLUSH 0x01000000u
#define FP_NAN 0x7FC00000u
#define FP_MIN_NORMAL 1.1754943508222875e-38   // 2^-126

static inline float fp_float(uint32_t u) { float f; FP_COPY(&f, &u, 4); return f; }
static inline uint32_t fp_bits(float f) { uint32_t u; FP_COPY(&u, &f, 4); return u; }
static inline uint32_t fp_is_nan(uint32_t u) { return (u & 0x7FFFFFFFu) > 0x7F800000u; }
static inline uint32_t fp_is_inf(uint32_t u) { return (u & 0x7FFFFFFFu) == 0x7F800000u; }
// the NaN that comes out when one goes in, or the unit's own
static inline uint32_t fp_nan_of(uint32_t a, uint32_t b)
{
    return fp_is_nan(a) ? a | 0x00400000u : (fp_is_nan(b) ? b | 0x00400000u : FP_NAN);
}

// `near` is the exact result rounded to nearest, `side` > 0 when the exact one is larger, < 0 when smaller,
// `size` its size (to see whether it is too small), sign the sign bit a flushed zero gets
static inline uint32_t fp_turn(uint32_t near, double side, double size, uint32_t sign, uint32_t mode)
{
    if ((mode & FP_FLUSH) && size != 0.0 && size < FP_MIN_NORMAL && size > -FP_MIN_NORMAL) return sign;
    const uint32_t how = mode & 3;
    if (how == 0 || side == 0.0) return near;
    const uint32_t negative = near >> 31;
    // one step up (towards +infinity) or down
    const int up = side > 0.0;
    if (how == 1 ? up != (int)negative : (how == 2) != up) return near;   // already on the wanted side
    if ((near & 0x7FFFFFFFu) == 0) return up ? 1u : 0x80000001u;
    return up != (int)negative ? near + 1 : near - 1;
}

static inline uint32_t fp_add_slow(uint32_t a, uint32_t b, uint32_t mode)
{
    const double x = fp_float(a), y = fp_float(b);
    if ((mode & FP_FLUSH) && (((a & 0x7FFFFFFFu) == 0) != ((b & 0x7FFFFFFFu) == 0))) return (a & 0x7FFFFFFFu) == 0 ? b : a;
    const double sum = x + y;
    // what the double sum lost (exact, Knuth): the two can be too far apart even for a double
    const double back = sum - x;
    const double lost = (x - (sum - back)) + (y - back);
    const float f = (float)sum;
    if (sum == 0.0) return (a >> 31) == (b >> 31) ? a : ((mode & 3) == 3 ? 0x80000000u : 0u);
    double side = sum - (double)f;
    if (fp_is_inf(fp_bits(f))) side = sum > 0 ? -1.0 : 1.0;
    if (side == 0.0) side = lost;
    return fp_turn(fp_bits(f), side, sum, fp_bits(f) & 0x80000000u, mode);
}
static inline uint32_t fp_add(uint32_t a, uint32_t b, uint32_t mode)
{
    const uint32_t r = fp_bits(fp_float(a) + fp_float(b));
    if (fp_is_nan(r)) return fp_nan_of(a, b);
    if (mode == 0 || fp_is_inf(a) || fp_is_inf(b)) return r;
    return fp_add_slow(a, b, mode);
}
static inline uint32_t fp_sub(uint32_t a, uint32_t b, uint32_t mode)
{
    const uint32_t r = fp_bits(fp_float(a) - fp_float(b));
    if (fp_is_nan(r)) return fp_nan_of(a, b);
    if (mode == 0 || fp_is_inf(a) || fp_is_inf(b)) return r;
    return fp_add_slow(a, b ^ 0x80000000u, mode);
}
static inline uint32_t fp_mul(uint32_t a, uint32_t b, uint32_t mode)
{
    const uint32_t r = fp_bits(fp_float(a) * fp_float(b));
    if (fp_is_nan(r)) return fp_nan_of(a, b);
    if (mode == 0 || fp_is_inf(a) || fp_is_inf(b)) return r;
    const double exact = (double)fp_float(a) * (double)fp_float(b);   // 48 bits: always fits
    const double side = fp_is_inf(r) ? (exact > 0 ? -1.0 : 1.0) : exact - (double)fp_float(r);
    return fp_turn(r, side, exact, (a ^ b) & 0x80000000u, mode);
}
// Dividing an ordinary number by zero leaves its marks in the control register (the only one of the
// unit's exceptions PPSSPP found games to look at)
static inline uint32_t fp_div(uint32_t a, uint32_t b, uint32_t* control)
{
    const uint32_t mode = *control & FP_MODE;
    *control &= ~(1u << 15);
    if ((b & 0x7FFFFFFFu) == 0 && (a & 0x7FFFFFFFu) != 0 && (a & 0x7F800000u) != 0x7F800000u)
        *control |= (*control & (1u << 10)) ? 1u << 15 : (1u << 15 | 1u << 5);
    const uint32_t r = fp_bits(fp_float(a) / fp_float(b));
    if (fp_is_nan(r)) return fp_nan_of(a, b);
    if (mode == 0 || fp_is_inf(a) || fp_is_inf(b) || (b & 0x7FFFFFFFu) == 0 || (a & 0x7FFFFFFFu) == 0) return r;
    const double x = fp_float(a), y = fp_float(b);
    // what is left over says on which side of the rounded quotient the exact one lies
    const double left = x - (double)fp_float(r) * y;
    const double side = fp_is_inf(r) ? ((a ^ b) >> 31 ? 1.0 : -1.0) : (y > 0 ? left : -left);
    return fp_turn(r, side, x / y, (a ^ b) & 0x80000000u, mode);
}
static inline uint32_t fp_sqrt(uint32_t a, uint32_t mode)
{
    if (fp_is_nan(a)) return a | 0x00400000u;
    if ((a & 0x7FFFFFFFu) == 0) return a;
    if (a >> 31) return FP_NAN;
    const float f = FP_SQRT(fp_float(a));
    if ((mode & 3) == 0 || fp_is_inf(a)) return fp_bits(f);
    return fp_turn(fp_bits(f), (double)fp_float(a) - (double)f * (double)f, 1.0, 0, mode);
}

// To an integer. how: 0 nearest (ties to even), 1 towards zero, 2 up, 3 down; past the ends: the end, NaN: the top one
static inline uint32_t fp_to_int(uint32_t a, uint32_t how)
{
    if (fp_is_nan(a)) return 0x7FFFFFFFu;
    const double v = fp_float(a);
    if (v >= 2147483648.0) return 0x7FFFFFFFu;
    if (v <= -2147483648.0) return 0x80000000u;
    const int64_t cut = (int64_t)v;
    const int64_t down = (double)cut > v ? cut - 1 : cut;
    const double left = v - (double)down;
    int64_t r = cut;
    if ((how & 3) == 0) r = (left > 0.5 || (left == 0.5 && (down & 1))) ? down + 1 : down;
    else if ((how & 3) == 2) r = left > 0.0 ? down + 1 : down;
    else if ((how & 3) == 3) r = down;
    return (uint32_t)(int32_t)r;
}
static inline uint32_t fp_from_int(uint32_t a, uint32_t mode)
{
    const float f = (float)(int32_t)a;
    if ((mode & 3) == 0) return fp_bits(f);
    return fp_turn(fp_bits(f), (double)(int32_t)a - (double)f, 1.0, 0, mode);
}

// c.<cond>.s: cond bit 0 "true if they can't be compared (a NaN)", bit 1 "equal", bit 2 "less"
static inline uint32_t fp_compare(uint32_t cond, uint32_t a, uint32_t b)
{
    if (fp_is_nan(a) || fp_is_nan(b)) return cond & 1;
    return ((cond & 2) && fp_float(a) == fp_float(b)) || ((cond & 4) && fp_float(a) < fp_float(b));
}
