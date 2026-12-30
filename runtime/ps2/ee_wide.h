// Copyright 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Modified for RecompArch: the rules of the console's numbers are the ones of ee_float.h (see there for where
// they come from); keeping them in doubles is ours.
//
// The console's exact numbers, four at a time, for code that calculates on and on with the same ones.
//
// WHY THIS WORKS, IN PLAIN WORDS
// A console number has 24 bits of mantissa, a PC's double has 53. A product of two console numbers has at most
// 48, so the PC multiplies them without rounding, and cutting off the lowest 29 bits gives what the console
// gives. A sum is the same: the console drops what lies far below the bigger number, and what is left spans at
// most 49 bits. The functions of ee_float4.h take a number apart and put it together again in every
// instruction; here it is widened once and stays a double until it is needed in memory's form.
//   * What is too big, or too small but not zero, is seen with one comparison for all four lanes; then the
//     functions of ee_float4.h decide.
//   * An accumulator that came from an overflow is kept as an infinity: whatever is added, the same comparison
//     sees it.
//   * The multiplier's missing carry (ee_float.h) can only matter where 8 certain bits of the product are 0, about
//     1 product in 256; such a lane is corrected on its own.
// It needs a shift by a different amount in every lane (AVX2). Without it the same names stand for the
// functions of ee_float4.h, so whoever uses them doesn't have to know. The same results either way.
// The PC's rounding must be the usual one ("to nearest"): only the sign of x - x depends on it.
#pragma once
#include "ee_float4.h"
#if defined(__AVX2__)
#include <immintrin.h>
#endif

namespace ee::wide
{
namespace // (of each build its own: the same names are different types with and without AVX2)
{
#define WIDE_FN static inline __attribute__((always_inline))
#if defined(__AVX2__)
typedef __m256d Num;  // four numbers
typedef __m256d Mask; // all ones in a lane where something is so (only the highest bit counts)
typedef __m256d Acc;  // an accumulator: infinity where it came from an overflow

WIDE_FN __m256i Bits64(__m256d x) { return _mm256_castpd_si256(x); }
WIDE_FN __m256d Real(__m256i x) { return _mm256_castsi256_pd(x); }
WIDE_FN __m256i Each(uint64_t v) { return _mm256_set1_epi64x((long long)v); }
WIDE_FN __m256d Size(__m256d x) { return _mm256_andnot_pd(_mm256_set1_pd(-0.0), x); }
WIDE_FN U4 Halves(__m256i x, bool upper) // the lower or upper half of each lane
{
    const __m256i r = _mm256_permutevar8x32_epi32(x, upper ? _mm256_setr_epi32(1, 3, 5, 7, 0, 0, 0, 0) : _mm256_setr_epi32(0, 2, 4, 6, 0, 0, 0, 0));
    return (U4)_mm256_castsi256_si128(r);
}
constexpr uint64_t KEPT = ~0ull << 29; // sign, exponent and the 23 bits of mantissa a console number has

WIDE_FN Num Widen(U4 x)
{
    const __m256i s = _mm256_cvtepi32_epi64((__m128i)x), sign = _mm256_and_si256(s, Each(1ull << 63));
    const __m256i body = _mm256_and_si256(_mm256_slli_epi64(s, 29), Each(0x0FFFFFFFE0000000ull));
    const __m256i zero = _mm256_cmpgt_epi64(Each(1ull << 52), body); // exponent 0
    return Real(_mm256_or_si256(sign, _mm256_andnot_si256(zero, _mm256_add_epi64(body, Each(896ull << 52)))));
}
WIDE_FN U4 Narrow(Num x) // (no infinities)
{
    const __m256i b = Bits64(x), body = _mm256_and_si256(b, Each(~0ull >> 1)), zero = _mm256_cmpeq_epi64(body, _mm256_setzero_si256());
    const __m256i n = _mm256_andnot_si256(zero, _mm256_srli_epi64(_mm256_sub_epi64(body, Each(896ull << 52)), 29));
    return Halves(_mm256_or_si256(n, _mm256_srli_epi64(_mm256_and_si256(b, Each(1ull << 63)), 32)), false);
}
WIDE_FN Mask Spread(U4 where) { return Real(_mm256_cvtepi32_epi64((__m128i)where)); }
WIDE_FN Acc InfinityWhere(Num v, Mask over)
{
    const Num infinity = _mm256_or_pd(_mm256_and_pd(v, _mm256_set1_pd(-0.0)), _mm256_set1_pd(__builtin_inf()));
    return _mm256_blendv_pd(v, infinity, over);
}
WIDE_FN Acc WidenAcc(U4 v, U4 over) { return InfinityWhere(Widen(v), Spread(over)); }
WIDE_FN Float4 NarrowAcc(Acc a) // (.under: nothing)
{
    const Mask over = _mm256_cmp_pd(Size(a), _mm256_set1_pd(__builtin_inf()), _CMP_EQ_OQ);
    const U4 o = Halves(Bits64(over), false), sign = Halves(Bits64(a), true) & FSIGN;
    return {Pick4(o, sign | FMAX, Narrow(_mm256_andnot_pd(over, a))), o, U4{}};
}
struct Out
{
    Num v;
    Mask over, under;
    Acc acc; // the same as an accumulator
};
WIDE_FN Out Plain(Num v) { return {v, _mm256_setzero_pd(), _mm256_setzero_pd(), v}; }

WIDE_FN bool OutOfRange(Num r) // too big, too small but not 0, or an infinity
{
    const Num a = Size(r);
    const Mask low = _mm256_and_pd(_mm256_cmp_pd(a, _mm256_set1_pd(0x1p-126), _CMP_LT_OQ), _mm256_cmp_pd(a, _mm256_setzero_pd(), _CMP_NEQ_OQ));
    return _mm256_movemask_pd(_mm256_or_pd(_mm256_cmp_pd(a, _mm256_set1_pd(0x1p129), _CMP_GE_OQ), low)) != 0;
}
WIDE_FN Num Sum(Num x, Num y)
{
    const Num ax = Size(x), ay = Size(y);
    const __m256i top = _mm256_srli_epi64(Bits64(_mm256_max_pd(ax, ay)), 52);
    const __m256i dx = _mm256_sub_epi64(top, _mm256_srli_epi64(Bits64(ax), 52)), dy = _mm256_sub_epi64(top, _mm256_srli_epi64(Bits64(ay), 52));
    // Of the smaller number only what reaches half a unit of the larger one's last bit counts.
    const __m256i mx = _mm256_andnot_si256(_mm256_cmpgt_epi64(dx, Each(24)), _mm256_sllv_epi64(Each(~0ull << 28), dx));
    const __m256i my = _mm256_andnot_si256(_mm256_cmpgt_epi64(dy, Each(24)), _mm256_sllv_epi64(Each(~0ull << 28), dy));
    return _mm256_and_pd(_mm256_add_pd(_mm256_and_pd(x, Real(mx)), _mm256_and_pd(y, Real(my))), Real(Each(KEPT)));
}
enum class Kind { ADD, MUL, MADD, MSUB };
[[gnu::noinline, gnu::cold]] static Out Rare(Acc acc, Num a, Num b, Kind kind)
{
    const Float4 c = NarrowAcc(acc);
    const U4 x = Narrow(a), y = Narrow(b);
    const Float4 r = kind == Kind::MUL ? FMul4(x, y) : kind == Kind::ADD ? FAdd4(x, y) : FMulAdd4(c.v, c.over, x, y, kind == Kind::MSUB);
    const Mask over = Spread(r.over);
    const Num v = Widen(r.v);
    return {v, over, Spread(r.under), InfinityWhere(v, over)};
}
// May the missing carry matter? It borrows from the bit under the last kept one. (Not in a product of 0: games' matrices are full of zeros, and two of three questions
// were only about them.)
WIDE_FN bool MayMissCarry(Num product, Num b)
{
    const __m256i low = _mm256_cmpeq_epi64(_mm256_and_si256(Bits64(product), Each(0xFFull << 21)), _mm256_setzero_si256());
    const __m256i round = _mm256_cmpeq_epi64(_mm256_and_si256(Bits64(b), Each(0xFFFFull << 29)), _mm256_setzero_si256());
    return !_mm256_testz_si256(_mm256_srli_epi64(_mm256_andnot_si256(round, low), 1), Bits64(product)); // (some lane is low, not round and not 0; the shift leaves out the sign)
}
// Is the multiplier's carry missing? FBoothLow of ee_float.h for four numbers at once, each in the lower half of its lane: bit 15 says that the array gives another one
// than the full product `full` has.
WIDE_FN __m256i BoothDiffers(__m256i a, __m256i b, __m256i full)
{
    const auto v32 = [](uint32_t v) { return _mm256_set1_epi32((int)v); };
    const __m256i one = v32(1);
    struct Row { __m256i data, negate; };
    struct Pair { __m256i lo, hi; };
    const auto row = [&](int n) -> Row {
        const __m256i digit = _mm256_and_si256(n ? _mm256_srli_epi32(b, n * 2 - 1) : _mm256_slli_epi32(b, 1), v32(7));
        const __m256i d = _mm256_slli_epi32(a, n * 2), plus = _mm256_add_epi32(digit, one); // (plus: 1 to 8)
        const __m256i twice = _mm256_cmpeq_epi32(_mm256_srli_epi32(plus, 1), v32(2));          // digit 3 or 4
        const __m256i neg = _mm256_and_si256(_mm256_cmpgt_epi32(digit, v32(3)), _mm256_cmpgt_epi32(v32(7), digit));
        const __m256i any = _mm256_cmpgt_epi32(_mm256_and_si256(plus, v32(7)), one);          // not 0 and not 7
        const __m256i sum = _mm256_add_epi32(d, _mm256_and_si256(d, twice));
        return {_mm256_and_si256(_mm256_xor_si256(sum, _mm256_and_si256(neg, v32(0u - (1u << n * 2)))), any), _mm256_and_si256(neg, v32(1u << n * 2))};
    };
    const auto add3 = [](__m256i x, __m256i y, __m256i z) -> Pair {
        const __m256i u = _mm256_xor_si256(x, y), c = _mm256_or_si256(_mm256_and_si256(u, z), _mm256_and_si256(x, y));
        return {_mm256_xor_si256(u, z), _mm256_add_epi32(c, c)};
    };
    const Row r0 = row(0), r1 = row(1), r2 = row(2), r3 = row(3), r4 = row(4), r5 = row(5), r6 = row(6), r7 = row(7);
    const Pair t0 = add3(r1.data, r2.data, r3.data);
    Pair t1 = add3(_mm256_and_si256(r4.data, v32(~0x7FFu)), _mm256_and_si256(r5.data, v32(~0xFFFu)), r6.data);
    t1.hi = _mm256_or_si256(t1.hi, _mm256_or_si256(r6.negate, _mm256_and_si256(r5.data, v32(0x800))));
    const __m256i last = _mm256_or_si256(r7.data, _mm256_add_epi32(_mm256_and_si256(r5.data, v32(0x400)), r5.negate));
    const Pair t2 = add3(r0.data, t0.lo, t0.hi), t3 = add3(last, t1.lo, t1.hi), t4 = add3(t2.hi, t3.lo, t3.hi), t5 = add3(t2.lo, t4.lo, t4.hi);
    // (of the two sums only bit 15 counts, and nothing below reaches it but the 1 of row 7)
    return _mm256_xor_si256(_mm256_xor_si256(t5.lo, _mm256_add_epi32(t5.hi, r7.negate)), full);
}
// The product again, exactly as the multiplier gives it: 0x8000 less in a lane where the carry is missing (FMulMantissa of ee_float.h).
[[gnu::noinline]] static Num Corrected(Num product, Num a, Num b)
{
    const __m256i x = Bits64(a), y = Bits64(b), low = Each(0x7FFFFF), top = Each(0x800000), none = _mm256_setzero_si256();
    const __m256i ma = _mm256_or_si256(_mm256_and_si256(_mm256_srli_epi64(x, 29), low), top), mb = _mm256_or_si256(_mm256_and_si256(_mm256_srli_epi64(y, 29), low), top);
    const __m256i full = _mm256_mul_epu32(ma, mb);
    // It reaches the bits that are kept only when the 23 below them are less than 0x8000, never when the lower 16 of b are 0, and 0 stays 0.
    const __m256i near = _mm256_cmpeq_epi64(_mm256_and_si256(full, Each(0x7F8000)), none), round = _mm256_cmpeq_epi64(_mm256_and_si256(mb, Each(0xFFFF)), none);
    const __m256i zero = _mm256_castpd_si256(_mm256_cmp_pd(product, _mm256_setzero_pd(), _CMP_EQ_OQ));
    const __m256i asked = _mm256_andnot_si256(_mm256_or_si256(round, zero), near);
    __m256i missing;
    if (_mm256_testz_si256(asked, _mm256_and_si256(ma, Each(0x7FFF))))
    {
        // The first number's lowest 15 bits are 0, as in 1, 2 or 0.75: what a program multiplies with most. Then nothing of the array's rows is left in the
        // columns that count but the signs of the first eight (Booth's digits 4 to 6), and the carry is there only when rows 0 to 4 have none and rows 5
        // and 7 are alike. (Worked out from FBoothLow for all 65,536 lower halves of b; the test compares it.)
        const __m256i signs = _mm256_andnot_si256(_mm256_and_si256(_mm256_slli_epi32(mb, 1), _mm256_slli_epi32(mb, 2)), mb);
        const __m256i alike = _mm256_xor_si256(signs, _mm256_srli_epi32(signs, 4)); // bit 11: row 5 against row 7
        const __m256i there = _mm256_cmpeq_epi64(_mm256_or_si256(_mm256_and_si256(signs, Each(0x2AA)), _mm256_and_si256(alike, Each(0x800))), none);
        missing = _mm256_andnot_si256(there, asked);
    }
    else
        missing = _mm256_and_si256(asked, _mm256_cmpeq_epi64(_mm256_and_si256(BoothDiffers(ma, mb, full), Each(0x8000)), Each(0x8000)));
    // One unit of the full product is 2 to the power of both exponents, less 23 each; 0x8000 of them have 15 more.
    const __m256i exponents = _mm256_add_epi64(_mm256_and_si256(_mm256_srli_epi64(x, 52), Each(0x7FF)), _mm256_and_si256(_mm256_srli_epi64(y, 52), Each(0x7FF)));
    const __m256i less = _mm256_or_si256(_mm256_slli_epi64(_mm256_sub_epi64(exponents, Each(1023 + 46 - 15)), 52), _mm256_and_si256(Bits64(product), Each(1ull << 63)));
    return _mm256_sub_pd(product, Real(_mm256_and_si256(less, missing)));
}
WIDE_FN Num Product(Num a, Num b)
{
    Num p = _mm256_mul_pd(a, b);
    if (__builtin_expect(MayMissCarry(p, b), 0))
        p = Corrected(p, a, b);
    return _mm256_and_pd(p, Real(Each(KEPT)));
}
WIDE_FN Num Minus(Num a) { return _mm256_xor_pd(a, _mm256_set1_pd(-0.0)); }
WIDE_FN Out Add(Num a, Num b)
{
    const Num r = Sum(a, b);
    return __builtin_expect(OutOfRange(r), 0) ? Rare(a, a, b, Kind::ADD) : Plain(r);
}
WIDE_FN Out Mul(Num a, Num b)
{
    const Num r = Product(a, b);
    return __builtin_expect(OutOfRange(r), 0) ? Rare(a, a, b, Kind::MUL) : Plain(r);
}
template <bool SUB> WIDE_FN Out MulAdd(Acc acc, Num a, Num b)
{
    const Num p = Product(a, b), r = Sum(acc, SUB ? Minus(p) : p);
    return __builtin_expect(OutOfRange(p) | OutOfRange(r), 0) ? Rare(acc, a, b, SUB ? Kind::MSUB : Kind::MADD) : Plain(r);
}
// Times 1, plus 0: what programs use to move numbers and to add to the accumulator.
WIDE_FN Out MulByOne(Num a) { return Plain(a); }
template <bool SUB> WIDE_FN Out MulAddOne(Acc acc, Num a)
{
    const Num r = Sum(acc, SUB ? Minus(a) : a);
    return __builtin_expect(OutOfRange(r), 0) ? Rare(acc, a, _mm256_set1_pd(1), SUB ? Kind::MSUB : Kind::MADD) : Plain(r);
}
WIDE_FN Out AddZero(Num a) { return Plain(_mm256_add_pd(a, _mm256_setzero_pd())); } // (-0 + 0 = 0)
WIDE_FN Out SubZero(Num a) { return Plain(a); }

template <int LANE> WIDE_FN Num Splat(Num a) { return _mm256_permute4x64_pd(a, LANE * 0x55); }
template <int X, int Y, int Z> WIDE_FN Num Turn(Num a) { return _mm256_permute4x64_pd(a, X | Y << 2 | Z << 4 | 3 << 6); }
// LANES here and below: x in bit 3, as in an instruction.
constexpr int Reversed(unsigned lanes) { return (int)((lanes & 1) << 3 | (lanes & 2) << 1 | (lanes & 4) >> 1 | (lanes & 8) >> 3); }
template <unsigned LANES> WIDE_FN Num Blend(Num old, Num now) { return _mm256_blend_pd(old, now, Reversed(LANES)); }
template <unsigned LANES> WIDE_FN Acc BlendAcc(Acc old, const Out& now) { return _mm256_blend_pd(old, now.acc, Reversed(LANES)); }
template <unsigned LANES> WIDE_FN Mask Only(Mask m) { return _mm256_blend_pd(_mm256_setzero_pd(), m, Reversed(LANES)); }
WIDE_FN Mask ZeroLanes(Num a) { return _mm256_cmp_pd(a, _mm256_setzero_pd(), _CMP_EQ_OQ); }
WIDE_FN Mask MinusLanes(Num a) { return a; }
WIDE_FN Mask Either(Mask a, Mask b) { return _mm256_or_pd(a, b); }
WIDE_FN bool Any(Mask m) { return _mm256_movemask_pd(m) != 0; }
WIDE_FN Mask FromBits(uint32_t bits) // (four of them each time compiled code is entered: a shift that brings each lane's bit to the top, which is all that counts)
{
    return Real(_mm256_sllv_epi64(Each(bits), _mm256_setr_epi64x(60, 61, 62, 63)));
}
WIDE_FN uint32_t Bits(Mask m) { return (uint32_t)(0xF7B3D591E6A2C480ull >> (_mm256_movemask_pd(m) * 4)) & 15; } // x in bit 3
#else
typedef U4 Num;
typedef U4 Mask;
typedef Float4 Acc; // (.under isn't used)
struct Out
{
    Num v;
    Mask over, under;
    Acc acc;
};
WIDE_FN Num Widen(U4 x) { return x; }
WIDE_FN U4 Narrow(Num x) { return x; }
WIDE_FN Mask Spread(U4 where) { return where; }
WIDE_FN Acc WidenAcc(U4 v, U4 over) { return {v, over, U4{}}; }
WIDE_FN Float4 NarrowAcc(Acc a) { return a; }
WIDE_FN Out Made(Float4 r) { return {r.v, r.over, r.under, r}; }
WIDE_FN Num Minus(Num a) { return a ^ FSIGN; }
WIDE_FN Out Add(Num a, Num b) { return Made(FAdd4(a, b)); }
WIDE_FN Out Mul(Num a, Num b) { return Made(FMul4(a, b)); }
template <bool SUB> WIDE_FN Out MulAdd(Acc acc, Num a, Num b) { return Made(FMulAdd4(acc.v, acc.over, a, b, SUB)); }
WIDE_FN Num ZeroIfTiny(Num a) { return Pick4((U4)((a & FEXP) == 0), a & FSIGN, a); }
WIDE_FN Out MulByOne(Num a) { return Made({ZeroIfTiny(a), U4{}, U4{}}); }
template <bool SUB> WIDE_FN Out MulAddOne(Acc acc, Num a)
{
    Float4 r = FAdd4(acc.v, ZeroIfTiny(a) ^ (SUB ? FSIGN : 0u));
    r.v = Pick4(acc.over, acc.v, r.v);
    r.over |= acc.over;
    r.under &= ~r.over;
    return Made(r);
}
WIDE_FN Out AddZero(Num a) { return Made({Pick4((U4)((a & FEXP) == 0), U4{}, a), U4{}, U4{}}); }
WIDE_FN Out SubZero(Num a) { return MulByOne(a); }
template <int LANE> WIDE_FN Num Splat(Num a) { return __builtin_shufflevector(a, a, LANE, LANE, LANE, LANE); }
template <int X, int Y, int Z> WIDE_FN Num Turn(Num a) { return __builtin_shufflevector(a, a, X, Y, Z, 3); }
template <unsigned LANES> WIDE_FN U4 LaneMask() { return {0u - (LANES >> 3 & 1), 0u - (LANES >> 2 & 1), 0u - (LANES >> 1 & 1), 0u - (LANES & 1)}; }
template <unsigned LANES> WIDE_FN Num Blend(Num old, Num now) { return Pick4(LaneMask<LANES>(), now, old); }
template <unsigned LANES> WIDE_FN Acc BlendAcc(Acc old, const Out& now) { return {Blend<LANES>(old.v, now.acc.v), Blend<LANES>(old.over, now.acc.over), U4{}}; }
template <unsigned LANES> WIDE_FN Mask Only(Mask m) { return m & LaneMask<LANES>(); }
WIDE_FN Mask ZeroLanes(Num a) { return (U4)((a & FEXP) == 0); }
WIDE_FN Mask MinusLanes(Num a) { return (U4)((S4)a < 0); }
WIDE_FN Mask Either(Mask a, Mask b) { return a | b; }
WIDE_FN bool Any(Mask m) { return Any4(m); }
WIDE_FN uint32_t Bits(Mask m) { return Bits4(m); }
WIDE_FN Mask FromBits(uint32_t bits) { return Spread(U4{0u - (bits >> 3 & 1), 0u - (bits >> 2 & 1), 0u - (bits >> 1 & 1), 0u - (bits & 1)}); }
#endif
WIDE_FN Out Sub(Num a, Num b) { return Add(a, Minus(b)); }
WIDE_FN Num Every(uint32_t v) { return Widen(U4{v, v, v, v}); }
#undef WIDE_FN
} // namespace
} // namespace ee::wide
