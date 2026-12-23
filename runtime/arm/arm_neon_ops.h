// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// NEON (ARMv7-A's vector instructions) as functions on small arrays, for the C++ of tools/arm/neon.py.
//
//   Put(s, d, Each<Add>(Get<uint8_t, 16>(s, n), Get<uint8_t, 16>(s, m), f));      VADD.I8 q, q, q
//
// s: the register file (32 doubles in 64 words); n, m, d: numbers of doubles; f: FPSCR.
//
// Plain loops of a fixed length: the compiler turns them into the PC's or phone's own vector
// instructions, and the same source is right on every processor. An operation that turns out to cost
// time can get a hand-written version beside its loop; the recorded results in
// tools/tests/arm_v7_vectors.txt then test it.
//
// NEON's floating point ignores FPSCR's modes: always to nearest, small numbers are zero, NaN results
// are the default one. The host's modes follow FPSCR (arm_vfp_host.h), so when the program has chosen
// another rounding, and wherever a PC's flushing could differ, the exact functions of arm_vfp.h work.
//
// Written from the ARM Architecture Reference Manual and checked against qemu-arm.
#include <stdint.h>
#include <string.h>

#include <type_traits>

#include "arm_v7.h"

namespace arm::neon
{
template <class T, int N> struct V
{
    T v[N];
};
template <class T, int N> inline V<T, N> Get(const uint32_t* s, unsigned d)
{
    V<T, N> r;
    memcpy(&r, s + 2 * d, sizeof r);
    return r;
}
template <class T, int N> inline void Put(uint32_t* s, unsigned d, V<T, N> value) { memcpy(s + 2 * d, &value, sizeof value); }
// One element, counted from the start of the register file
template <class T> inline T Lane(const uint32_t* s, unsigned lane)
{
    T r;
    memcpy(&r, (const char*)s + lane * sizeof(T), sizeof(T));
    return r;
}
template <class T> inline void PutLane(uint32_t* s, unsigned lane, T value) { memcpy((char*)s + lane * sizeof(T), &value, sizeof(T)); }
template <class T, int N> inline V<T, N> All(T value)
{
    V<T, N> r;
    for (int i = 0; i < N; i++) r.v[i] = value;
    return r;
}

template <class T> struct Sizes;
template <> struct Sizes<int8_t> { using Wide = int16_t; };
template <> struct Sizes<uint8_t> { using Wide = uint16_t; };
template <> struct Sizes<int16_t> { using Wide = int32_t; using Half = int8_t; using HalfU = uint8_t; };
template <> struct Sizes<uint16_t> { using Wide = uint32_t; using Half = uint8_t; using HalfU = uint8_t; };
template <> struct Sizes<int32_t> { using Wide = int64_t; using Half = int16_t; using HalfU = uint16_t; };
template <> struct Sizes<uint32_t> { using Wide = uint64_t; using Half = uint16_t; using HalfU = uint16_t; };
template <> struct Sizes<int64_t> { using Half = int32_t; using HalfU = uint32_t; };
template <> struct Sizes<uint64_t> { using Half = uint32_t; using HalfU = uint32_t; };
template <class T> using Wide = typename Sizes<T>::Wide;
template <class T> using U = std::make_unsigned_t<T>;
template <class T> constexpr int kBits = sizeof(T) * 8;
template <class T> constexpr T kMax = std::is_signed_v<T> ? (T)((U<T>)~(U<T>)0 >> 1) : (T) ~(T)0;
template <class T> constexpr T kMin = std::is_signed_v<T> ? (T)((U<T>)1 << (kBits<T> - 1)) : (T)0;
// Arithmetic on element types smaller than int happens in int; this keeps multiplications defined
template <class T> using Calc = std::conditional_t<sizeof(T) == 8, uint64_t, uint32_t>;

template <class To, class From> inline To Clamp(From v, uint32_t& f)
{
    if constexpr (std::is_signed_v<From>)
    {
        if (v < (From)kMin<To>) { f |= v7::kSaturated; return kMin<To>; }
    }
    if (v > (From)kMax<To>) { f |= v7::kSaturated; return kMax<To>; }
    return (To)v;
}

// ---- whole numbers: one element of each operand ----
#define NEON_OP(name, body) \
    struct name { template <class T> static inline T Of(T a, T b, uint32_t& f) { (void)f; return (T)(body); } }
NEON_OP(Add, (Calc<T>)a + (Calc<T>)b);
NEON_OP(Sub, (Calc<T>)a - (Calc<T>)b);
NEON_OP(Mul, (Calc<T>)a * (Calc<T>)b);
NEON_OP(And, a & b);
NEON_OP(Bic, a & ~b);
NEON_OP(Orr, a | b);
NEON_OP(Orn, a | ~b);
NEON_OP(Eor, a ^ b);
NEON_OP(Max, a > b ? a : b);
NEON_OP(Min, a < b ? a : b);
NEON_OP(Gt, a > b ? -1 : 0);
NEON_OP(Ge, a >= b ? -1 : 0);
NEON_OP(Eq, a == b ? -1 : 0);
NEON_OP(Tst, (a & b) ? -1 : 0);
NEON_OP(Abd, a > b ? (Calc<T>)a - (Calc<T>)b : (Calc<T>)b - (Calc<T>)a);
NEON_OP(HAdd, ((int64_t)a + (int64_t)b) >> 1);
NEON_OP(RHAdd, ((int64_t)a + (int64_t)b + 1) >> 1);
NEON_OP(HSub, ((int64_t)a - (int64_t)b) >> 1);
#undef NEON_OP
struct QAdd
{
    template <class T> static inline T Of(T a, T b, uint32_t& f)
    {
        T r;
        if (!__builtin_add_overflow(a, b, &r)) return r;
        f |= v7::kSaturated;
        return std::is_signed_v<T> && a < 0 ? kMin<T> : kMax<T>;
    }
};
struct QSub
{
    template <class T> static inline T Of(T a, T b, uint32_t& f)
    {
        T r;
        if (!__builtin_sub_overflow(a, b, &r)) return r;
        f |= v7::kSaturated;
        return !std::is_signed_v<T> || a < 0 ? kMin<T> : kMax<T>;
    }
};
// Multiplying without carries (P8)
inline uint16_t PolyMul(uint8_t a, uint8_t b)
{
    uint32_t r = 0;
    for (int i = 0; i < 8; i++) r ^= (b >> i & 1) ? (uint32_t)a << i : 0;
    return (uint16_t)r;
}
struct MulP { template <class T> static inline T Of(T a, T b, uint32_t&) { return (T)PolyMul(a, b); } };
template <bool Round> struct DMulH
{
    template <class T> static inline T Of(T a, T b, uint32_t& f)
    {
        const int64_t p = (int64_t)a * b * 2 + (Round ? (int64_t)1 << (kBits<T> - 1) : 0);
        // (only the lowest number times itself gets past the end; as 32 bits that is still within 64)
        if (a == kMin<T> && b == kMin<T>) { f |= v7::kSaturated; return kMax<T>; }
        return Clamp<T>(p >> kBits<T>, f);
    }
};
// Shifted by the low byte of b: left if positive, else right
template <bool Round, bool Saturate> struct ShiftBy
{
    template <class T> static inline T Of(T a, T b, uint32_t& f)
    {
        const int by = (int8_t)b, bits = kBits<T>;
        if (by >= 0)
        {
            if (by >= bits)
            {
                if (!Saturate || !a) return 0;
                f |= v7::kSaturated;
                return std::is_signed_v<T> && a < 0 ? kMin<T> : kMax<T>;
            }
            const T r = (T)((Calc<T>)a << by);
            if (Saturate && (T)(r >> by) != a) { f |= v7::kSaturated; return std::is_signed_v<T> && a < 0 ? kMin<T> : kMax<T>; }
            return r;
        }
        return ShiftRight<T>(a, -by);
    }
    template <class T> static inline T ShiftRight(T a, int by)      // by: 1 to 128
    {
        const int bits = kBits<T>;
        if (by > bits) return !Round && std::is_signed_v<T> && a < 0 ? (T)-1 : (T)0;
        const T half = (T)(a >> (by - 1));
        if (!Round) return (T)(half >> 1);
        return (T)((T)(half >> 1) + (T)(half & 1));
    }
};
template <class Op, class T, int N> inline V<T, N> Each(V<T, N> a, V<T, N> b, uint32_t& f)
{
    V<T, N> r;
    for (int i = 0; i < N; i++) r.v[i] = Op::Of(a.v[i], b.v[i], f);
    return r;
}
// d + (a op b), d - (a op b)
template <class Op, class T, int N> inline V<T, N> Plus(V<T, N> d, V<T, N> a, V<T, N> b, uint32_t& f)
{
    return Each<Add>(d, Each<Op>(a, b, f), f);
}
template <class Op, class T, int N> inline V<T, N> Minus(V<T, N> d, V<T, N> a, V<T, N> b, uint32_t& f)
{
    return Each<Sub>(d, Each<Op>(a, b, f), f);
}
// The bits of a where the mask is set, else those of b
template <class T, int N> inline V<T, N> Select(V<T, N> mask, V<T, N> a, V<T, N> b)
{
    V<T, N> r;
    for (int i = 0; i < N; i++) r.v[i] = (T)((a.v[i] & mask.v[i]) | (b.v[i] & ~mask.v[i]));
    return r;
}
template <class Op, class T, int N> inline V<T, N> Pairs(V<T, N> a, V<T, N> b, uint32_t& f)
{
    V<T, N> r;
    for (int i = 0; i < N / 2; i++)
    {
        r.v[i] = Op::Of(a.v[2 * i], a.v[2 * i + 1], f);
        r.v[N / 2 + i] = Op::Of(b.v[2 * i], b.v[2 * i + 1], f);
    }
    return r;
}

// ---- results of twice or half the width ----
template <class T, int N> inline V<Wide<T>, N> Long(V<T, N> a)
{
    V<Wide<T>, N> r;
    for (int i = 0; i < N; i++) r.v[i] = a.v[i];
    return r;
}
template <class T, int N> inline V<uint16_t, N> LongMulP(V<T, N> a, V<T, N> b)
{
    V<uint16_t, N> r;
    for (int i = 0; i < N; i++) r.v[i] = PolyMul(a.v[i], b.v[i]);
    return r;
}
// Twice the product, held at the limit
template <class T, int N> inline V<Wide<T>, N> LongDMul(V<T, N> a, V<T, N> b, uint32_t& f)
{
    V<Wide<T>, N> r;
    for (int i = 0; i < N; i++)
    {
        const Wide<T> p = (Wide<T>)((Wide<T>)a.v[i] * b.v[i]);
        r.v[i] = QAdd::Of(p, p, f);
    }
    return r;
}
template <bool Round, class T, int N> inline V<typename Sizes<T>::Half, N> HighHalf(V<T, N> a)
{
    V<typename Sizes<T>::Half, N> r;
    const int half = kBits<T> / 2;
    for (int i = 0; i < N; i++) r.v[i] = (typename Sizes<T>::Half)(((U<T>)a.v[i] + (Round ? (Calc<T>)1 << (half - 1) : 0)) >> half);
    return r;
}
template <class To, class T, int N> inline V<To, N> Narrow(V<T, N> a)
{
    V<To, N> r;
    for (int i = 0; i < N; i++) r.v[i] = (To)a.v[i];
    return r;
}
template <class To, class T, int N> inline V<To, N> Saturated(V<T, N> a, uint32_t& f)
{
    V<To, N> r;
    for (int i = 0; i < N; i++)
    {
        if constexpr (std::is_signed_v<T> && !std::is_signed_v<To>)
        {
            if (a.v[i] < 0) { f |= v7::kSaturated; r.v[i] = 0; }
            else r.v[i] = Clamp<To>((U<T>)a.v[i], f);
        }
        else r.v[i] = Clamp<To>(a.v[i], f);
    }
    return r;
}
// Neighbours added together, twice as wide
template <class T, int N> inline V<Wide<T>, N / 2> PairsLong(V<T, N> a)
{
    V<Wide<T>, N / 2> r;
    for (int i = 0; i < N / 2; i++) r.v[i] = (Wide<T>)((Wide<T>)a.v[2 * i] + (Wide<T>)a.v[2 * i + 1]);
    return r;
}

// ---- shifts by a constant ----
template <bool Round, class T, int N> inline V<T, N> Right(V<T, N> a, int by)       // by: 1 to the width
{
    V<T, N> r;
    for (int i = 0; i < N; i++) r.v[i] = ShiftBy<Round, false>::template ShiftRight<T>(a.v[i], by);
    return r;
}
template <class T, int N> inline V<T, N> Left(V<T, N> a, int by)                    // by: 0 to the width - 1
{
    V<T, N> r;
    for (int i = 0; i < N; i++) r.v[i] = (T)((Calc<T>)a.v[i] << by);
    return r;
}
template <class To, class T, int N> inline V<To, N> LeftSaturated(V<T, N> a, int by, uint32_t& f)
{
    V<To, N> r;
    for (int i = 0; i < N; i++)
    {
        if constexpr (std::is_signed_v<T> && !std::is_signed_v<To>)
        {
            if (a.v[i] < 0) { f |= v7::kSaturated; r.v[i] = 0; continue; }
        }
        r.v[i] = ShiftBy<false, true>::template Of<To>((To)a.v[i], (To)by, f);
    }
    return r;
}
// Shifted and put into d: the bits the shift leaves empty stay d's
template <class T, int N> inline V<T, N> Insert(V<T, N> d, V<T, N> a, int by, bool left)
{
    V<T, N> r;
    const int bits = kBits<T>;
    for (int i = 0; i < N; i++)
    {
        const T all = (T) ~(T)0;
        const T mask = left ? (T)((Calc<T>)all << by) : by == bits ? (T)0 : (T)(all >> by);
        const T moved = left ? (T)((Calc<T>)a.v[i] << by) : by == bits ? (T)0 : (T)(a.v[i] >> by);
        r.v[i] = (T)((d.v[i] & (T)~mask) | moved);
    }
    return r;
}

// ---- one operand ----
#define NEON_OP(name, body) \
    struct name { template <class T> static inline T Of(T a, uint32_t& f) { (void)f; return (T)(body); } }
NEON_OP(Not, ~a);
NEON_OP(AbsI, a < 0 ? 0 - (Calc<T>)a : (Calc<T>)a);
NEON_OP(NegI, 0 - (Calc<T>)a);
NEON_OP(QAbs, a < 0 ? QSub::Of((T)0, a, f) : a);
NEON_OP(QNeg, QSub::Of((T)0, a, f));
NEON_OP(Gt0, a > 0 ? -1 : 0);
NEON_OP(Ge0, a >= 0 ? -1 : 0);
NEON_OP(Eq0, a == 0 ? -1 : 0);
NEON_OP(Le0, a <= 0 ? -1 : 0);
NEON_OP(Lt0, a < 0 ? -1 : 0);
NEON_OP(Cnt, __builtin_popcount(a));
NEON_OP(Clz, a ? __builtin_clz((uint32_t)a) - (32 - kBits<T>) : kBits<T>);
#undef NEON_OP
struct Cls      // how many bits behind the sign are like it
{
    template <class T> static inline T Of(T a, uint32_t& f) { return (T)(Clz::Of<U<T>>((U<T>)(a ^ (a >> (kBits<T> - 1))), f) - 1); }
};
template <class Op, class T, int N> inline V<T, N> Each1(V<T, N> a, uint32_t& f)
{
    V<T, N> r;
    for (int i = 0; i < N; i++) r.v[i] = Op::Of(a.v[i], f);
    return r;
}
// The elements of every group of G turned round
template <int G, class T, int N> inline V<T, N> Reverse(V<T, N> a)
{
    V<T, N> r;
    for (int i = 0; i < N; i++) r.v[i] = a.v[i ^ (G - 1)];
    return r;
}

// ---- floating point: patterns of singles ----
constexpr uint32_t kMode = vfp::kFlushToZero | vfp::kDefaultNan;
inline uint32_t Flush(uint32_t a) { return a & 0x7F800000u ? a : a & 0x80000000u; }
template <class Fast, class Exact> inline uint32_t Fp(uint32_t a, uint32_t b, uint32_t f, Fast fast, Exact exact)
{
    if (__builtin_expect(!(f & 3u << 22), 1))
    {
        const uint32_t r = vfp::host::BitsOf(fast(vfp::host::Value(Flush(a)), vfp::host::Value(Flush(b))));
        if (!vfp::host::Doubtful(r)) return Flush(r);
    }
    uint32_t mode = kMode;
    return exact(a, b, mode);
}
struct FAdd { static inline uint32_t Of(uint32_t a, uint32_t b, uint32_t& f) { return Fp(a, b, f, [](float x, float y) { return x + y; }, [](uint32_t x, uint32_t y, uint32_t& m) { return vfp::Add(x, y, m); }); } };
struct FSub { static inline uint32_t Of(uint32_t a, uint32_t b, uint32_t& f) { return Fp(a, b, f, [](float x, float y) { return x - y; }, [](uint32_t x, uint32_t y, uint32_t& m) { return vfp::Sub(x, y, m); }); } };
struct FMul { static inline uint32_t Of(uint32_t a, uint32_t b, uint32_t& f) { return Fp(a, b, f, [](float x, float y) { return x * y; }, [](uint32_t x, uint32_t y, uint32_t& m) { return vfp::Mul(x, y, m); }); } };
struct FAbd { static inline uint32_t Of(uint32_t a, uint32_t b, uint32_t& f) { return vfp::Abs(FSub::Of(a, b, f)); } };
#define NEON_COMPARE(name, body) \
    struct name { static inline uint32_t Of(uint32_t a, uint32_t b, uint32_t&) { const float x = vfp::host::Value(Flush(a)), y = vfp::host::Value(Flush(b)); return (body) ? ~0u : 0u; } }
NEON_COMPARE(FEq, x == y);
NEON_COMPARE(FGe, x >= y);
NEON_COMPARE(FGt, x > y);
NEON_COMPARE(FAbsGe, __builtin_fabsf(x) >= __builtin_fabsf(y));
NEON_COMPARE(FAbsGt, __builtin_fabsf(x) > __builtin_fabsf(y));
#undef NEON_COMPARE
template <bool Larger> struct FPick     // maximum or minimum; -0 is below +0
{
    static inline uint32_t Of(uint32_t a, uint32_t b, uint32_t&)
    {
        if (v7::IsNan(a) || v7::IsNan(b)) return 0x7FC00000u;
        a = Flush(a), b = Flush(b);
        const float x = vfp::host::Value(a), y = vfp::host::Value(b);
        if (x == y) return Larger ? a & b : a | b;      // (equal numbers have equal bits but for the zeros' sign)
        return (x > y) == Larger ? a : b;
    }
};
using FMax = FPick<true>;
using FMin = FPick<false>;
template <class Op, int N> inline V<uint32_t, N> FPlus(V<uint32_t, N> d, V<uint32_t, N> a, V<uint32_t, N> b, uint32_t& f)
{
    return Each<Op>(d, Each<FMul>(a, b, f), f);     // (rounded twice: ARMv7's NEON has no fused one before VFPv4)
}
// One step of Newton's method for 1/x and 1/sqrt(x)
struct RecipStep
{
    static inline uint32_t Of(uint32_t a, uint32_t b, uint32_t& f)
    {
        a = Flush(a), b = Flush(b);
        const uint32_t x = vfp::Abs(a), y = vfp::Abs(b);
        if ((x == 0x7F800000u && !y) || (y == 0x7F800000u && !x)) return 0x40000000u;       // 2
        return FSub::Of(0x40000000u, FMul::Of(a, b, f), f);
    }
};
struct RootStep
{
    static inline uint32_t Of(uint32_t a, uint32_t b, uint32_t& f)
    {
        a = Flush(a), b = Flush(b);
        const uint32_t x = vfp::Abs(a), y = vfp::Abs(b);
        if ((x == 0x7F800000u && !y) || (y == 0x7F800000u && !x)) return 0x3FC00000u;       // 1.5
        return FMul::Of(FSub::Of(0x40400000u, FMul::Of(a, b, f), f), 0x3F000000u, f);
    }
};
struct FAbs1 { static inline uint32_t Of(uint32_t a, uint32_t&) { return vfp::Abs(a); } };
struct FNeg1 { static inline uint32_t Of(uint32_t a, uint32_t&) { return vfp::Neg(a); } };
template <class Op, bool Swapped> struct With0
{
    static inline uint32_t Of(uint32_t a, uint32_t& f) { return Swapped ? Op::Of(0u, a, f) : Op::Of(a, 0u, f); }
};
// First guesses for 1/x and 1/sqrt(x), 8 bits good. ARM's manual gives the formula; whole numbers here.
inline uint32_t RecipGuess(uint32_t top)        // top: 256 to 511, x * 512 for x in [0.5, 1) -> the guess * 256
{
    return ((1u << 19) / (2 * top + 1) + 1) >> 1;
}
inline uint32_t RootGuess(uint32_t top, bool low)   // low: x in [0.25, 0.5), top = x * 512; else top = x * 256 -> the guess * 256
{
    // the largest r with r * r * x <= 2^16 (in halves, then rounded)
    const uint64_t x = low ? 2 * top + 1 : 2 * (2 * top + 1);       // (middle of the step) * 1024
    uint32_t r = 512;
    while ((uint64_t)(r + 1) * (r + 1) * x <= (1ull << 28)) r++;    // (r / 512)^2 * x / 1024 <= 1
    return (r + 1) >> 1;
}
struct RecipU { static inline uint32_t Of(uint32_t a, uint32_t&) { return a >> 31 ? RecipGuess(a >> 23) << 23 : ~0u; } };
struct RootU
{
    static inline uint32_t Of(uint32_t a, uint32_t&)
    {
        if (!(a >> 30)) return ~0u;
        return a >> 31 ? RootGuess(a >> 24, false) << 23 : RootGuess(a >> 23, true) << 23;
    }
};
struct RecipF
{
    static inline uint32_t Of(uint32_t a, uint32_t&)
    {
        if (v7::IsNan(a)) return 0x7FC00000u;
        const uint32_t sign = a & 0x80000000u, field = a >> 23 & 0xFF;
        if (field == 255) return sign;
        if (!field) return sign | 0x7F800000u;
        if (field >= 253) return sign;              // (the result would be too small)
        return sign | (253 - field) << 23 | (RecipGuess(256 | (a >> 15 & 0xFF)) & 0xFF) << 15;
    }
};
struct RootF
{
    static inline uint32_t Of(uint32_t a, uint32_t&)
    {
        if (v7::IsNan(a)) return 0x7FC00000u;
        const uint32_t field = a >> 23 & 0xFF;
        if (!field) return (a & 0x80000000u) | 0x7F800000u;
        if (a >> 31) return 0x7FC00000u;
        if (field == 255) return 0;
        const uint32_t digits = 256 | (a >> 15 & 0xFF);
        const uint32_t guess = RootGuess(digits >> 1, field & 1);
        return (380 - field) / 2 << 23 | (guess & 0xFF) << 15;
    }
};
template <bool Signed> struct FromInt1
{
    static inline uint32_t Of(uint32_t a, uint32_t&) { uint32_t mode = kMode; return vfp::FromInt<uint32_t>(a, Signed, mode); }
};
template <bool Signed, int N> inline V<uint32_t, N> FromFixedV(V<uint32_t, N> a, int digits)
{
    uint32_t mode = kMode;
    for (int i = 0; i < N; i++) a.v[i] = v7::FromFixed<uint32_t>(a.v[i], digits, 32, Signed, mode);
    return a;
}
template <bool Signed, int N> inline V<uint32_t, N> ToFixedV(V<uint32_t, N> a, int digits)
{
    uint32_t mode = kMode;
    for (int i = 0; i < N; i++) a.v[i] = v7::ToFixed<uint32_t>(a.v[i], digits, 32, Signed, mode);
    return a;
}
inline V<uint16_t, 4> ToHalves(V<uint32_t, 4> a, uint32_t& f)
{
    V<uint16_t, 4> r;
    uint32_t mode = kMode | (f & v7::kOtherHalf);
    for (int i = 0; i < 4; i++) r.v[i] = v7::ToHalf(a.v[i], mode);
    return r;
}
inline V<uint32_t, 4> FromHalves(V<uint16_t, 4> a, uint32_t& f)
{
    V<uint32_t, 4> r;
    uint32_t mode = kMode | (f & v7::kOtherHalf);
    for (int i = 0; i < 4; i++) r.v[i] = v7::FromHalf(a.v[i], mode);
    return r;
}

// ---- moving elements about ----
template <int N> inline V<uint8_t, N> Extract(V<uint8_t, N> a, V<uint8_t, N> b, int from)
{
    V<uint8_t, N> r;
    for (int i = 0; i < N; i++) r.v[i] = i + from < N ? a.v[i + from] : b.v[i + from - N];
    return r;
}
// The bytes that m's bytes choose from `count` registers; one past the end gives 0, or leaves d's (VTBX)
inline void Table(uint32_t* s, unsigned d, unsigned n, unsigned count, unsigned m, bool keep)
{
    uint8_t from[32];
    memcpy(from, s + 2 * n, 8 * count);
    const V<uint8_t, 8> by = Get<uint8_t, 8>(s, m);
    V<uint8_t, 8> r = Get<uint8_t, 8>(s, d);
    for (int i = 0; i < 8; i++)
    {
        if (by.v[i] < 8 * count) r.v[i] = from[by.v[i]];
        else if (!keep) r.v[i] = 0;
    }
    Put(s, d, r);
}
// These change both registers. (The same register twice: ARM calls it unpredictable; nothing special here)
template <class T, int N> inline void Swap(uint32_t* s, unsigned d, unsigned m)
{
    const V<T, N> a = Get<T, N>(s, d), b = Get<T, N>(s, m);
    Put(s, d, b), Put(s, m, a);
}
template <class T, int N> inline void Transpose(uint32_t* s, unsigned d, unsigned m)
{
    V<T, N> a = Get<T, N>(s, d), b = Get<T, N>(s, m);
    for (int i = 0; i < N; i += 2)
    {
        const T t = a.v[i + 1];
        a.v[i + 1] = b.v[i], b.v[i] = t;
    }
    Put(s, d, a), Put(s, m, b);
}
template <class T, int N> inline void Unzip(uint32_t* s, unsigned d, unsigned m)
{
    const V<T, N> a = Get<T, N>(s, d), b = Get<T, N>(s, m);
    V<T, N> x, y;
    for (int i = 0; i < N; i++)
    {
        x.v[i] = 2 * i < N ? a.v[2 * i] : b.v[2 * i - N];
        y.v[i] = 2 * i + 1 < N ? a.v[2 * i + 1] : b.v[2 * i + 1 - N];
    }
    Put(s, d, x), Put(s, m, y);
}
template <class T, int N> inline void Zip(uint32_t* s, unsigned d, unsigned m)
{
    const V<T, N> a = Get<T, N>(s, d), b = Get<T, N>(s, m);
    V<T, 2 * N> r;
    for (int i = 0; i < N; i++) r.v[2 * i] = a.v[i], r.v[2 * i + 1] = b.v[i];
    V<T, N> x, y;
    memcpy(&x, &r.v[0], sizeof x), memcpy(&y, &r.v[N], sizeof y);
    Put(s, d, x), Put(s, m, y);
}
}   // namespace arm::neon
