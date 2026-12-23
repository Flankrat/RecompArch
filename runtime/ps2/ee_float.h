// Copyright 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Modified for RecompArch: adapted from the exact software floats GitHubProUser67 wrote for PCSX2
// (PS2Float.cpp in pull request 12001, commit 81fe6c9a8d33, GPL-3.0+; not merged into PCSX2 when this
// was written, December 2026, so it is no part of a PCSX2 release): the multiplier's Booth recoding and adder tree,
// the divide and square root digit selection, the bits an addition drops, and which result wins when
// a multiply-add overflows. Rewritten as plain functions on 32-bit numbers, with a shortcut in the
// multiplication that skips the slow part where it can't matter.
//
// WHAT IS SPECIAL ABOUT THE PS2'S FLOATS
//   * There is no infinity and no "not a number": the highest exponent is one more range of ordinary
//     numbers, and what is too big becomes the largest number (0x7FFFFFFF).
//   * There are no denormals: a number too small for the format is read and written as zero.
//   * Results are cut off, not rounded, and the hardware saves a few adders: a sum ignores the low
//     bits of the smaller number, a product can come out one step too small (1.0 * x is not always x),
//     and quotients and roots follow the divider's own digit rule.
// Games were tuned on that hardware: collision tests, AI and recorded demos of some depend on the last
// bit. So the functions here give the console's bits, not a close value.
//
// Everything here, in ee_ops.h and in vu_ops.h is `static`: a game's code may be built for this PC's processor
// (AVX2 and later) and linked with code built for any PC. With plain `inline` functions the linker keeps one copy
// for both, and that may be the one an older processor can't run.
#pragma once
#include <cstdint>

namespace ee
{
inline constexpr uint32_t FMAX = 0x7FFFFFFFu, FSIGN = 0x80000000u, FEXP = 0x7F800000u;

// What went wrong in a calculation (the unit's status flags are set from this).
enum FloatFlags : uint8_t
{
    F_OK = 0,
    F_OVER = 1,    // too big: the largest number came out
    F_UNDER = 2,   // too small: zero came out
    F_INVALID = 4, // 0 / 0, or the root of a negative number
    F_DIVZERO = 8  // x / 0
};
struct FloatResult
{
    uint32_t v;
    uint8_t flags;
};

static inline uint32_t FExponent(uint32_t x) { return (x >> 23) & 0xFF; }
static inline uint32_t FMantissa(uint32_t x) { return (x & 0x7FFFFF) | 0x800000; }
static inline bool FIsZero(uint32_t x) { return (x & FEXP) == 0; } // denormals count as zero

static inline FloatResult FPack(uint32_t sign, int32_t exponent, uint32_t mantissa24)
{
    if (exponent > 255)
        return {sign | FMAX, F_OVER};
    if (exponent < 1)
        return {sign, F_UNDER};
    return {sign | (uint32_t)exponent << 23 | (mantissa24 & 0x7FFFFF), F_OK};
}

static inline FloatResult FAdd(uint32_t a, uint32_t b)
{
    if (FIsZero(a) || FIsZero(b))
    {
        if (!FIsZero(a))
            return {a, F_OK};
        if (!FIsZero(b))
            return {b, F_OK};
        return {a & b & FSIGN, F_OK}; // only (-0) + (-0) is -0
    }
    if ((a & 0x7FFFFFFF) < (b & 0x7FFFFFFF)) // a: the larger one
    {
        const uint32_t t = a;
        a = b;
        b = t;
    }
    const uint32_t shift = FExponent(a) - FExponent(b);
    if (shift >= 25)
        return {a, F_OK};
    // The hardware keeps one bit below the larger number's last one; the rest of the smaller number
    // is dropped before the addition.
    uint32_t mb = FMantissa(b);
    if (shift > 1)
        mb &= ~0u << (shift - 1);
    const uint64_t la = (uint64_t)FMantissa(a) << 24, lb = ((uint64_t)mb << 24) >> shift;
    const uint64_t sum = ((a ^ b) & FSIGN) ? la - lb : la + lb;
    if (sum == 0)
        return {0, F_OK};
    // Back to 24 bits, cutting off what is left over.
    const int top = 63 - __builtin_clzll(sum); // 47 when nothing moved
    const uint32_t mantissa = (uint32_t)(top >= 23 ? sum >> (top - 23) : sum << (23 - top));
    return FPack(a & FSIGN, (int32_t)FExponent(a) + top - 47, mantissa);
}
static inline FloatResult FSub(uint32_t a, uint32_t b) { return FAdd(a, b ^ FSIGN); }

// The multiplier's array: b is taken three bits at a time (Booth's method), giving rows that are added
// by carry-save adders. The hardware leaves out the lowest columns, so the carry out of them is
// sometimes missing: then the product is one unit of bit 15 too small.
static inline uint32_t FBoothLow(uint32_t a, uint32_t b)
{
    struct Row
    {
        uint32_t data, negate;
    };
    struct Pair
    {
        uint32_t lo, hi;
    };
    auto row = [a, b](uint32_t n) -> Row {
        const uint32_t digit = (n ? b >> (n * 2 - 1) : b << 1) & 7;
        uint32_t d = a << (n * 2);
        d += (digit == 3 || digit == 4) ? d : 0;
        const uint32_t neg = (digit >= 4 && digit <= 6) ? ~0u : 0, pos = 1u << (n * 2);
        d ^= neg & (0u - pos);
        d &= (digit >= 1 && digit <= 6) ? ~0u : 0;
        return {d, neg & pos};
    };
    auto add3 = [](uint32_t x, uint32_t y, uint32_t z) -> Pair {
        const uint32_t u = x ^ y;
        return {u ^ z, ((u & z) | (x & y)) << 1};
    };
    const Row r0 = row(0), r1 = row(1), r2 = row(2), r3 = row(3), r4 = row(4), r5 = row(5), r6 = row(6);
    Row r7 = row(7);
    const Pair t0 = add3(r1.data, r2.data, r3.data);
    Pair t1 = add3(r4.data & ~0x7FFu, r5.data & ~0xFFFu, r6.data);
    t1.hi |= r6.negate | (r5.data & 0x800);
    r7.data |= (r5.data & 0x400) + r5.negate;
    const Pair t2 = add3(r0.data, t0.lo, t0.hi), t3 = add3(r7.data, t1.lo, t1.hi);
    const Pair t4 = add3(t2.hi, t3.lo, t3.hi);
    const Pair t5 = add3(t2.lo, t4.lo, t4.hi);
    return (t5.lo & ~0x7FFFu) + ((t5.hi + r7.negate) & ~0x7FFFu);
}

static inline uint64_t FMulMantissa(uint32_t a, uint32_t b)
{
    const uint64_t full = (uint64_t)a * b;
    // Shortcut (ours): the missing carry takes 0x8000 away. That reaches the 24 bits that are kept only
    // when the 23 bits below them are smaller than that (1 product in 250 of random numbers, more of
    // round ones), and never when the low 16 bits of b are zero: the omitted columns hold nothing then.
    if ((full & 0x7FFFFF) >= 0x8000 || (b & 0xFFFF) == 0)
        return full;
    return full - ((FBoothLow(a, b) ^ (uint32_t)full) & 0x8000);
}

static inline FloatResult FMul(uint32_t a, uint32_t b)
{
    const uint32_t sign = (a ^ b) & FSIGN;
    if (FIsZero(a) || FIsZero(b))
        return {sign, F_OK};
    int32_t exponent = (int32_t)(FExponent(a) + FExponent(b)) - 127;
    uint32_t mantissa = (uint32_t)(FMulMantissa(FMantissa(a), FMantissa(b)) >> 23);
    if (mantissa > 0xFFFFFF)
    {
        mantissa >>= 1;
        exponent++;
    }
    return FPack(sign, exponent, mantissa);
}

// acc + a * b (or acc - a * b). acc_over: the accumulator itself came from an overflow; the unit
// remembers that, and an overflow anywhere decides the result by itself.
static inline FloatResult FMulAdd(uint32_t acc, bool acc_over, uint32_t a, uint32_t b, bool subtract)
{
    const FloatResult product = FMul(a, b);
    if (acc_over && !(product.flags & F_OVER))
        return {acc, F_OVER};
    if (product.flags & F_OVER)
        return {((product.v & FSIGN) != 0) != subtract ? 0xFFFFFFFFu : FMAX, F_OVER};
    return subtract ? FSub(acc, product.v) : FAdd(acc, product.v);
}

// Divider and square root: 25 steps that each choose the next digit (-1, 0 or 1) from an estimate of
// the remainder, which is kept as two numbers (sum and carry) so no step waits for a long addition.
struct FRemainder
{
    uint32_t sum, carry;
};
static inline int32_t FNextDigit(FRemainder r)
{
    const uint32_t low = (1u << 24) - 1;
    const int32_t estimate = (int32_t)(((r.sum & ~low) + r.carry) | (r.sum & low));
    return estimate >= (1 << 23) ? 1 : estimate < -(1 << 24) ? -1 : 0;
}
static inline int32_t FStep(FRemainder& r, int32_t digit, uint32_t amount)
{
    const uint32_t add = digit > 0 ? ~amount : digit < 0 ? amount : 0;
    r.carry += digit > 0;
    const uint32_t u = r.sum ^ r.carry;
    const FRemainder next = {u ^ add, ((r.sum & r.carry) | (u & add)) << 1};
    const int32_t following = FNextDigit(digit ? next : r);
    r = {next.sum << 1, next.carry << 1};
    return following;
}

static inline FloatResult FDiv(uint32_t a, uint32_t b)
{
    const uint32_t sign = (a ^ b) & FSIGN;
    if (FIsZero(b))
        return {sign | FMAX, FIsZero(a) ? F_INVALID : F_DIVZERO};
    if (FIsZero(a))
        return {sign, F_OK};
    FRemainder r = {FMantissa(a) << 2, 0};
    const uint32_t divisor = FMantissa(b) << 2;
    uint32_t quotient = 0;
    int32_t digit = 1;
    for (int i = 0; i < 25; i++)
    {
        quotient = (quotient << 1) + (uint32_t)digit;
        digit = FStep(r, digit, divisor);
    }
    int32_t exponent = (int32_t)FExponent(a) - (int32_t)FExponent(b) + 126;
    if (quotient >= 1u << 24)
    {
        exponent++;
        quotient >>= 1;
    }
    return FPack(sign, exponent, quotient);
}

// The root of |a|; F_INVALID says a was negative.
static inline FloatResult FSqrt(uint32_t a)
{
    const uint8_t flags = (a & FSIGN) ? F_INVALID : F_OK;
    if (FIsZero(a))
        return {0, flags};
    uint32_t m = FMantissa(a) << 1;
    if (!(a & 0x800000)) // an odd power of two: take one more bit in
        m <<= 1;
    FRemainder r = {m, 0};
    uint32_t root = 0;
    int32_t digit = 1;
    for (int i = 0; i < 25; i++)
    {
        const uint32_t amount = root + (uint32_t)(digit * (1 << (24 - i)));
        root += (uint32_t)(digit * (1 << (25 - i)));
        digit = FStep(r, digit, amount);
    }
    return {((root >> 2) & 0x7FFFFF) | ((FExponent(a) + 127) >> 1) << 23, flags};
}

static inline FloatResult FRsqrt(uint32_t a, uint32_t b)
{
    const FloatResult root = FSqrt(b);
    FloatResult r = FDiv(a, root.v);
    r.flags |= root.flags;
    return r;
}

// Comparing: as signed numbers, with every zero (and denormal) equal.
static inline int64_t FOrder(uint32_t x)
{
    if (FIsZero(x))
        return 0;
    const int64_t v = x & 0x7FFFFFFF;
    return (x & FSIGN) ? -v : v;
}

// To a whole number: cut off, and the nearest end of the range when it doesn't fit.
static inline uint32_t FToInt(uint32_t x)
{
    const int32_t e = (int32_t)FExponent(x) - 127;
    if (e < 0)
        return 0;
    if (e >= 31)
        return (x & FSIGN) ? 0x80000000u : 0x7FFFFFFFu;
    const uint32_t m = FMantissa(x), v = e >= 23 ? m << (e - 23) : m >> (23 - e);
    return (x & FSIGN) ? 0u - v : v;
}
// From a whole number: cut off after 24 bits.
static inline uint32_t FFromInt(uint32_t x)
{
    if (x == 0)
        return 0;
    const uint32_t sign = x & FSIGN, v = sign ? 0u - x : x;
    const int top = 31 - __builtin_clz(v);
    return sign | (uint32_t)(top + 127) << 23 | ((top >= 23 ? v >> (top - 23) : v << (23 - top)) & 0x7FFFFF);
}
} // namespace ee
