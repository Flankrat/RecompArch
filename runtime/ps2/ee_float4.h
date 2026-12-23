// Copyright 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Modified for RecompArch: the addition and multiplication of ee_float.h (see there for where they come
// from), four at a time.
//
// The same bits as the plain functions, several times faster. It is all whole-number work, so the four
// lanes can go side by side in clang's portable vectors (SSE and AVX on a PC, NEON on a phone). Two
// tricks replace the parts that need a decision per lane: the place of a sum's highest bit is read off a
// conversion to double, which is exact for numbers this small, and the multiplier's missing carry (it can
// only matter where the 23 bits below the result are small: 1 product in 256) sends all four lanes to
// the plain function.
#pragma once
#include <cstring>

#include "ee_float.h"

namespace ee
{
typedef uint32_t U4 __attribute__((vector_size(16)));
typedef int32_t S4 __attribute__((vector_size(16)));
typedef uint64_t D4 __attribute__((vector_size(32)));

struct Float4
{
    U4 v;
    U4 over, under; // all ones in a lane where it happened
};
#define FL4 static inline __attribute__((always_inline))
FL4 U4 Pick4(U4 where, U4 yes, U4 no) { return (where & yes) | (~where & no); }
FL4 bool Any4(U4 x)
{
    uint64_t d[2];
    std::memcpy(d, &x, 16);
    return (d[0] | d[1]) != 0;
}
// (macros: a function that takes or returns 32-byte vectors changes its calling rules with the build's CPU options)
#define WIDE4(x) __builtin_convertvector(x, D4)
#define NARROW4(x) __builtin_convertvector(x, U4)
FL4 U4 Exponent4(U4 x) { return x >> 23 & 0xFF; }
FL4 U4 Mantissa4(U4 x) { return (x & 0x7FFFFF) | 0x800000; }
FL4 Float4 Pack4(U4 sign, U4 exponent, U4 mantissa) // (exponent: signed)
{
    const U4 over = (U4)((S4)exponent > 255), under = (U4)((S4)exponent < 1);
    const U4 v = exponent << 23 | (mantissa & 0x7FFFFF);
    return {sign | (((v & ~over) | (over & 0x7FFFFFFF)) & ~under), over, under};
}

FL4 Float4 FAdd4(U4 x, U4 y)
{
    const U4 swap = (U4)((x & 0x7FFFFFFF) < (y & 0x7FFFFFFF));
    const U4 a = Pick4(swap, y, x), b = Pick4(swap, x, y); // a: the larger one
    const U4 ea = Exponent4(a), eb = Exponent4(b), shift = ea - eb;
    const U4 far = (U4)(shift >= 25), b_zero = (U4)(eb == 0), a_zero = (U4)(ea == 0);
    const U4 few = shift & 31; // (a "far" lane is replaced below)
    const U4 dropped = Pick4((U4)(few > 1), ((U4){1, 1, 1, 1} << (few - 1 & 31)) - 1, (U4){});
    const D4 la = WIDE4(Mantissa4(a)) << 24, lb = (WIDE4(Mantissa4(b) & ~dropped) << 24) >> WIDE4(few);
    const D4 minus = WIDE4((a ^ b) >> 31); // 1: the signs differ
    const D4 sum = la + ((lb ^ (0 - minus)) + minus);
    // As a double: 2^52 + sum has the sum in its lowest bits; taking 2^52 away leaves the sum itself.
    typedef double F4 __attribute__((vector_size(32)));
    const F4 real = (F4)(sum | 0x4330000000000000ull) - 0x1p52;
    const D4 bits = (D4)real;
    const U4 top = NARROW4(bits >> 52) - 1023, mantissa = NARROW4(bits >> 29); // cut off, as the console does
    Float4 r = Pack4(a & FSIGN, ea + top - 47, mantissa);
    const U4 none = (U4)NARROW4((D4)(sum == 0));
    const U4 plain = far | b_zero; // the larger one is the answer
    r.v = Pick4(plain, Pick4(a_zero, a & b & FSIGN, a), r.v & ~none);
    r.over &= ~(plain | none);
    r.under &= ~(plain | none);
    return r;
}

FL4 Float4 FMul4(U4 a, U4 b)
{
    const U4 ea = Exponent4(a), eb = Exponent4(b), sign = (a ^ b) & FSIGN, zero = (U4)(ea == 0) | (U4)(eb == 0);
    const D4 full = WIDE4(Mantissa4(a)) * WIDE4(Mantissa4(b));
    const U4 low = NARROW4(full);
    if (__builtin_expect(Any4((U4)((low & 0x7FFFFF) < 0x8000) & (U4)((b & 0xFFFF) != 0) & ~zero), 0))
    {
        Float4 r;
        for (int n = 0; n < 4; n++)
        {
            const FloatResult one = FMul(a[n], b[n]);
            r.v[n] = one.v, r.over[n] = (one.flags & F_OVER) ? ~0u : 0, r.under[n] = (one.flags & F_UNDER) ? ~0u : 0;
        }
        return r;
    }
    const U4 high = NARROW4(full >> 23), more = high >> 24; // 1: the product has 48 bits, not 47
    Float4 r = Pack4(sign, ea + eb - 127 + more, high >> more);
    r.v = Pick4(zero, sign, r.v);
    r.over &= ~zero;
    r.under &= ~zero;
    return r;
}

FL4 Float4 FMulAdd4(U4 acc, U4 acc_over, U4 a, U4 b, bool subtract)
{
    const Float4 product = FMul4(a, b);
    const U4 term = product.v ^ (subtract ? FSIGN : 0u);
    Float4 r = FAdd4(acc, term);
    const U4 kept = acc_over & ~product.over;
    r.v = Pick4(product.over, term | 0x7FFFFFFF, Pick4(kept, acc, r.v));
    r.over |= product.over | acc_over;
    r.under &= ~r.over;
    return r;
}
// One bit per lane, x in bit 3, from a vector of all ones or zeros.
FL4 uint32_t Bits4(U4 where)
{
    const U4 b = where & (U4){8, 4, 2, 1};
    uint64_t d[2];
    std::memcpy(d, &b, 16);
    d[0] |= d[1];
    return (uint32_t)(d[0] | d[0] >> 32);
}
#undef FL4
#undef WIDE4
#undef NARROW4
} // namespace ee
