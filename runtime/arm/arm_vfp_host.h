// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// ARM floating point done by the PC's (or phone's) own floating-point unit, for compiled game code:
// arm_vfp.h's functions, fast. Wherever the two could differ the exact function takes over:
//
//   * a NaN comes out: ARM chooses which NaN, and how it looks, its own way;
//   * the result is exactly the smallest normal number while small results are flushed to zero: ARM
//     flushes by the size before rounding, a PC after it.
//
// Everything else is the same bits on both, given the same rounding and flushing: SetHostFpu() must
// have run with the FPSCR in use (on entry into game code, and whenever the game writes FPSCR), and
// LeaveHostFpu() before host code runs that expects the usual settings.
//
// One thing is given up: FPSCR's six "this happened" flags (inexact, overflow...) are not collected
// here. A program that reads them needs the exact functions (define ARM_VFP_EXACT).
//
// Code that includes this must be compiled with -frounding-math -ffp-contract=off, or the compiler
// works constants out with the wrong rounding or joins a multiply and an add.
#include <stdint.h>

#include "arm_vfp.h"

#if defined(__x86_64__) || defined(_M_X64)
#include <xmmintrin.h>
#endif

namespace arm::vfp
{
// The host's rounding, flush-to-zero and default-NaN settings from ARM's
inline void SetHostFpu(uint32_t fpscr)
{
#if defined(__x86_64__) || defined(_M_X64)
    const uint32_t mode = fpscr >> 22 & 3;   // nearest, up, down, zero; a PC has up and down the other way round
    const uint32_t host = (mode == 1 ? 2u : mode == 2 ? 1u : mode) << 13;
    _mm_setcsr(0x1F80u | host | (fpscr & kFlushToZero ? 0x8040u : 0u));   // (exceptions masked; results and operands flushed)
#elif defined(__aarch64__)
    const uint64_t host = fpscr & (kFlushToZero | kDefaultNan | 3u << 22);   // the same bits as in the 32-bit ARM
    __asm__ volatile("msr fpcr, %0" : : "r"(host));
#else
#error "no floating-point settings for this processor yet"
#endif
}
inline void LeaveHostFpu() { SetHostFpu(0); }

namespace host
{
template <class Bits> struct Types;
template <> struct Types<uint32_t>
{
    using Float = float;
    static constexpr uint32_t kInfinity = 0x7F800000u, kSmallest = 0x00800000u;
};
template <> struct Types<uint64_t>
{
    using Float = double;
    static constexpr uint64_t kInfinity = 0x7FF0000000000000ull, kSmallest = 0x0010000000000000ull;
};
template <class Bits> using Float = typename Types<Bits>::Float;
template <class Bits> inline Float<Bits> Value(Bits b) { return __builtin_bit_cast(Float<Bits>, b); }
inline uint32_t BitsOf(float v) { return __builtin_bit_cast(uint32_t, v); }
inline uint64_t BitsOf(double v) { return __builtin_bit_cast(uint64_t, v); }
// (a - 1 turns "above infinity or equal to the smallest" into two cheap compares)
template <class Bits> inline bool Doubtful(Bits result)
{
    const Bits size = Abs(result);
    return __builtin_expect(size > Types<Bits>::kInfinity || size == Types<Bits>::kSmallest, 0);
}

#ifdef ARM_VFP_EXACT
#define ARM_VFP_HOST(fast, exact) return exact
#else
#define ARM_VFP_HOST(fast, exact)       \
    const auto result = BitsOf(fast);   \
    return Doubtful(result) ? exact : result
#endif

template <class Bits> inline Bits Add(Bits a, Bits b, uint32_t& fpscr)
{
    ARM_VFP_HOST(Value(a) + Value(b), vfp::Add(a, b, fpscr));
}
template <class Bits> inline Bits Sub(Bits a, Bits b, uint32_t& fpscr)
{
    ARM_VFP_HOST(Value(a) - Value(b), vfp::Sub(a, b, fpscr));
}
template <class Bits> inline Bits Mul(Bits a, Bits b, uint32_t& fpscr)
{
    ARM_VFP_HOST(Value(a) * Value(b), vfp::Mul(a, b, fpscr));
}
template <class Bits> inline Bits Div(Bits a, Bits b, uint32_t& fpscr)
{
    ARM_VFP_HOST(Value(a) / Value(b), vfp::Div(a, b, fpscr));
}
inline uint32_t Sqrt(uint32_t a, uint32_t& fpscr) { ARM_VFP_HOST(__builtin_sqrtf(Value(a)), vfp::Sqrt(a, fpscr)); }
inline uint64_t Sqrt(uint64_t a, uint32_t& fpscr) { ARM_VFP_HOST(__builtin_sqrt(Value(a)), vfp::Sqrt(a, fpscr)); }
inline uint64_t SingleToDouble(uint32_t a, uint32_t& fpscr) { ARM_VFP_HOST((double)Value(a), vfp::SingleToDouble(a, fpscr)); }
inline uint32_t DoubleToSingle(uint64_t a, uint32_t& fpscr) { ARM_VFP_HOST((float)Value(a), vfp::DoubleToSingle(a, fpscr)); }
template <class Bits> inline Bits FromInt(uint32_t a, bool isSigned, uint32_t& fpscr)
{
    ARM_VFP_HOST(isSigned ? (Float<Bits>)(int32_t)a : (Float<Bits>)a, vfp::FromInt<Bits>(a, isSigned, fpscr));
}
#undef ARM_VFP_HOST

// Sets FPSCR's N Z C V
template <class Bits> inline void Compare(Bits a, Bits b, bool withSignal, uint32_t& fpscr)
{
    const Float<Bits> x = Value(a), y = Value(b);
    uint32_t flags;
    if (x < y) flags = 0x80000000u;
    else if (x == y) flags = 0x60000000u;
    else if (x > y) flags = 0x20000000u;
    else flags = vfp::Compare(a, b, withSignal, fpscr);   // a NaN
    fpscr = (fpscr & ~kFlagsMask) | flags;
}
// towardsZero: whatever FPSCR's rounding is
template <class Bits> inline uint32_t ToInt(Bits a, bool isSigned, bool towardsZero, uint32_t& fpscr)
{
    const Round mode = towardsZero ? Round::Zero : RoundingMode(fpscr);
#ifndef ARM_VFP_EXACT
    const Float<Bits> x = Value(a);
    if (mode == Round::Zero)   // (what C's conversion does; the limits keep it defined)
    {
        if (isSigned ? x > (Float<Bits>)-2147483648.0 && x < (Float<Bits>)2147483648.0 : x >= 0 && x < (Float<Bits>)4294967296.0)
            return isSigned ? (uint32_t)(int32_t)x : (uint32_t)x;
    }
#endif
    return vfp::ToInt(a, isSigned, mode, fpscr);
}
}   // namespace host
}   // namespace arm::vfp

// The register file's part of the macros tools/arm/v6k.py uses (runtime/arm/arm_state.h has the rest)
#define ARM_SET_FPSCR(value) arm_set_fpscr(c, (value))
#ifdef RECOMP_ARM_STATE_H
inline void arm_set_fpscr(ArmCtx* c, uint32_t value)
{
    c->fpscr = value & arm::vfp::kFpscrWritable;
    arm::vfp::SetHostFpu(c->fpscr);
}
#endif
