// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// ARMv7-A's additions to ARMv6K (PlayStation Vita) as inline functions, for the C++ of
// tools/arm/v7a.py: bit reversal, VFPv3's conversions. NEON is in arm_neon_ops.h. Written from the
// ARM Architecture Reference Manual and checked against qemu-arm.
#include <stdint.h>

#include "arm_vfp_host.h"

static inline uint32_t arm_rbit(uint32_t v)
{
    v = (v >> 1 & 0x55555555u) | (v & 0x55555555u) << 1;
    v = (v >> 2 & 0x33333333u) | (v & 0x33333333u) << 2;
    v = (v >> 4 & 0x0F0F0F0Fu) | (v & 0x0F0F0F0Fu) << 4;
    return v << 24 | (v & 0xFF00u) << 8 | (v >> 8 & 0xFF00u) | v >> 24;
}

namespace arm::v7
{
constexpr uint32_t kSaturated = 1u << 27, kOtherHalf = 1u << 26;    // FPSCR's QC and AHP
constexpr uint32_t kFpscrWritable = 0xFFC0009F;                     // (no traps, no short vectors)

// A number as whole mantissa and exponent: value = m * 2^e. Not for NaN and infinity.
struct Parts
{
    bool negative;
    uint64_t m;
    int e;
};
inline Parts Split(uint32_t a, bool flush)
{
    const uint32_t field = a >> 23 & 0xFF, low = a & 0x7FFFFF;
    if (!field) return {(a >> 31) != 0, flush ? 0 : low, -149};
    return {(a >> 31) != 0, low | 0x800000, (int)field - 150};
}
inline Parts Split(uint64_t a, bool flush)
{
    const uint32_t field = (uint32_t)(a >> 52) & 0x7FF;
    const uint64_t low = a & 0xFFFFFFFFFFFFFull;
    if (!field) return {(a >> 63) != 0, flush ? 0 : low, -1074};
    return {(a >> 63) != 0, low | 1ull << 52, (int)field - 1075};
}
constexpr bool IsNan(uint32_t a) { return (a & 0x7FFFFFFFu) > 0x7F800000u; }
constexpr bool IsNan(uint64_t a) { return (a & 0x7FFFFFFFFFFFFFFFull) > 0x7FF0000000000000ull; }

// To fixed point: `digits` bits behind the point, rounded towards zero, held at the limits of `size`
// bits. The result fills the register, sign included.
template <class Bits> inline Bits ToFixed(Bits a, int digits, int size, bool isSigned, uint32_t& fpscr)
{
    if (IsNan(a)) return 0;
    const Parts p = Split(a, true);         // (a denormal is less than one step in any case)
    const uint64_t limit = isSigned ? (1ull << (size - 1)) - (p.negative ? 0 : 1) : p.negative ? 0 : (1ull << size) - 1;
    const int by = p.e + digits;
    uint64_t v = by <= -64 ? 0 : by < 0 ? p.m >> -by : !p.m ? 0 : by >= 11 && (p.m >> (63 - (by < 63 ? by : 63))) ? ~0ull : p.m << by;
    if (v > limit) v = limit;
    (void)fpscr;
    return p.negative ? (Bits)(0 - v) : (Bits)v;
}
// From fixed point: the low `size` bits of the register. Always rounds to nearest.
template <class Bits> inline Bits FromFixed(Bits a, int digits, int size, bool isSigned, uint32_t& fpscr)
{
    uint32_t v = (uint32_t)a;
    if (size == 16) v = isSigned ? (uint32_t)(int32_t)(int16_t)v : v & 0xFFFFu;
    uint32_t nearest = fpscr & ~(3u << 22);
    Bits r = vfp::FromInt<Bits>(v, isSigned, nearest);
    if (r) r -= (Bits)digits << (sizeof(Bits) == 4 ? 23 : 52);      // (never small enough to leave the normal numbers)
    return r;
}

inline uint32_t FromHalf(uint16_t h, uint32_t& fpscr)
{
    const uint32_t sign = (uint32_t)(h & 0x8000) << 16, field = h >> 10 & 31;
    uint32_t low = h & 0x3FF;
    if (field == 31 && !(fpscr & kOtherHalf))
    {
        if (!low) return sign | 0x7F800000u;
        return fpscr & vfp::kDefaultNan ? 0x7FC00000u : sign | 0x7FC00000u | low << 13;
    }
    if (field) return sign | (field + 112) << 23 | low << 13;
    if (!low) return sign;
    int e = 113;
    while (!(low & 0x400)) low <<= 1, e--;
    return sign | (uint32_t)e << 23 | (low & 0x3FF) << 13;
}
inline uint16_t ToHalf(uint32_t a, uint32_t& fpscr)
{
    const uint32_t sign = a >> 16 & 0x8000;
    const bool other = (fpscr & kOtherHalf) != 0;
    if (IsNan(a))
    {
        if (other) return (uint16_t)sign;
        return (uint16_t)(fpscr & vfp::kDefaultNan ? 0x7E00u : sign | 0x7E00u | (a >> 13 & 0x1FF));
    }
    if ((a & 0x7FFFFFFFu) == 0x7F800000u) return (uint16_t)(sign | (other ? 0x7FFFu : 0x7C00u));
    const Parts p = Split(a, (fpscr & vfp::kFlushToZero) != 0);
    if (!p.m) return (uint16_t)sign;
    // the exponent of the result's last digit; 2^-24 is the smallest a half has
    int last = p.e + 13;
    if (last < -24) last = -24;
    const int by = last - p.e;
    const uint64_t kept = by > 40 ? 0 : p.m >> by, rest = by > 40 ? 1 : p.m & ((1ull << by) - 1), half = by > 40 ? 2 : 1ull << (by - 1);
    bool up = false;
    switch (vfp::RoundingMode(fpscr))
    {
    case vfp::Round::Nearest: up = rest > half || (rest == half && (kept & 1)); break;
    case vfp::Round::Up: up = rest && !p.negative; break;
    case vfp::Round::Down: up = rest && p.negative; break;
    case vfp::Round::Zero: break;
    }
    const uint64_t m = kept + up;
    // counting on from the exponent below lets a carry out of the digits raise it by itself
    const uint32_t field = (uint32_t)(last + 24);
    const uint32_t bits = (uint32_t)m + (field << 10);
    if (bits < (other ? 0x8000u : 0x7C00u)) return (uint16_t)(sign | bits);
    if (other) return (uint16_t)(sign | 0x7FFFu);
    const vfp::Round mode = vfp::RoundingMode(fpscr);
    const bool infinite = mode == vfp::Round::Nearest || (mode == vfp::Round::Up && !p.negative) || (mode == vfp::Round::Down && p.negative);
    return (uint16_t)(sign | (infinite ? 0x7C00u : 0x7BFFu));
}
}   // namespace arm::v7

#define ARM_SET_FPSCR_V7(value) arm_set_fpscr_v7(c, (value))
#define ARM_VREGS (c->s)
#ifdef RECOMP_ARM_STATE_H
inline void arm_set_fpscr_v7(ArmCtx* c, uint32_t value)
{
    c->fpscr = value & arm::v7::kFpscrWritable;
    arm::vfp::SetHostFpu(c->fpscr);
}
#endif
