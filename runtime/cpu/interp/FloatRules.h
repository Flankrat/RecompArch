// Copyright 2018 Dolphin Emulator Project
// Copyright 2009 Dolphin Emulator Project
// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// Moved/adapted for RecompArch (C2c, 2026-12) from Dolphin's Common/FloatUtils.cpp
// (ClassifyDouble, ClassifyFloat), Common/FloatUtils.h (MakeQuiet and the float bit masks),
// Core/PowerPC/Interpreter/Interpreter_FPUtils.h (SetFPException, UpdateFPExceptionSummary,
// PPC_NAN) and Core/PowerPC/Gekko.h (the FPSCR bit masks), as pure functions on values and FPSCR
// words: the one definition of these rules that the ported interpreter (FloatUtils.h,
// Interpreter_FPUtils.h) and the recompiled code (runtime/cpu/ppc_context.h) both use.
// Includes nothing, so it compiles in the game's library too (no C or C++ library there):
// __builtin_bit_cast instead of std::bit_cast, the constants written out. The program
// exception (CheckFPExceptions) and the interpreter's RECOMP_INTERP_SKIP_FPSCR_STATUS
// switch stay with the callers.

#pragma once

namespace FloatRules
{
using u32 = __UINT32_TYPE__;
using u64 = __UINT64_TYPE__;
static_assert(sizeof(u32) == 4 && sizeof(u64) == 8, "FloatRules integer sizes");

inline constexpr u64 DOUBLE_SIGN = 0x8000000000000000ULL;
inline constexpr u64 DOUBLE_EXP = 0x7FF0000000000000ULL;
inline constexpr u64 DOUBLE_FRAC = 0x000FFFFFFFFFFFFFULL;
inline constexpr u64 DOUBLE_QBIT = 0x0008000000000000ULL;   // the is-quiet bit of a NaN
inline constexpr u64 DOUBLE_ZERO = 0x0000000000000000ULL;
inline constexpr u32 FLOAT_SIGN = 0x80000000U;
inline constexpr u32 FLOAT_EXP = 0x7F800000U;
inline constexpr u32 FLOAT_FRAC = 0x007FFFFFU;
inline constexpr u32 FLOAT_ZERO = 0x00000000U;

// the PowerPC's default NaN (positive, quiet), the result of an invalid operation on numbers
inline constexpr u64 DEFAULT_NAN_BITS = 0x7FF8000000000000ULL;

// FPSCR bits (bit 0 = least significant)
inline constexpr u32 FPSCR_FX = 0x80000000U;
inline constexpr u32 FPSCR_FEX = 0x40000000U;
inline constexpr u32 FPSCR_VX = 0x20000000U;
// VXSNAN VXISI VXIDI VXZDZ VXIMZ VXVC (bits 24-19) and VXSOFT VXSQRT VXCVI (bits 10-8)
inline constexpr u32 FPSCR_VX_ANY = 0x01F80700U;
// the enables VE OE UE ZE XE (bits 7-3); shifted left by 22 they line up with VX OX UX ZX XX
inline constexpr u32 FPSCR_ANY_E = 0x000000F8U;

// FPRF classes (C and FPCC, the 5 bits FPSCR keeps at 12-16)
enum : u32
{
  CLASS_QNAN = 0x11,
  CLASS_NINF = 0x9,
  CLASS_NN = 0x8,
  CLASS_ND = 0x18,
  CLASS_NZ = 0x12,
  CLASS_PZ = 0x2,
  CLASS_PD = 0x14,
  CLASS_PN = 0x4,
  CLASS_PINF = 0x5,
};

// FPRF class of a double (PowerPC conventions, so it goes straight into FPSCR[FPRF])
inline constexpr u32 ClassifyDouble(double dvalue)
{
  const u64 ivalue = __builtin_bit_cast(u64, dvalue);
  const u64 sign = ivalue & DOUBLE_SIGN;
  const u64 exp = ivalue & DOUBLE_EXP;

  if (exp > DOUBLE_ZERO && exp < DOUBLE_EXP)
    return sign ? CLASS_NN : CLASS_PN;   // normal

  const u64 mantissa = ivalue & DOUBLE_FRAC;
  if (mantissa)
  {
    if (exp)
      return CLASS_QNAN;   // any NaN
    return sign ? CLASS_ND : CLASS_PD;   // denormal
  }

  if (exp)
    return sign ? CLASS_NINF : CLASS_PINF;

  return sign ? CLASS_NZ : CLASS_PZ;
}

// FPRF class of a single-precision value
inline constexpr u32 ClassifyFloat(float fvalue)
{
  const u32 ivalue = __builtin_bit_cast(u32, fvalue);
  const u32 sign = ivalue & FLOAT_SIGN;
  const u32 exp = ivalue & FLOAT_EXP;

  if (exp > FLOAT_ZERO && exp < FLOAT_EXP)
    return sign ? CLASS_NN : CLASS_PN;

  const u32 mantissa = ivalue & FLOAT_FRAC;
  if (mantissa)
  {
    if (exp)
      return CLASS_QNAN;
    return sign ? CLASS_ND : CLASS_PD;
  }

  if (exp)
    return sign ? CLASS_NINF : CLASS_PINF;

  return sign ? CLASS_NZ : CLASS_PZ;
}

// a NaN made quiet (the is-quiet bit set; anything else unchanged)
inline constexpr double MakeQuiet(double d)
{
  return __builtin_bit_cast(double, __builtin_bit_cast(u64, d) | DOUBLE_QBIT);
}

inline constexpr double DefaultNaN()
{
  return __builtin_bit_cast(double, DEFAULT_NAN_BITS);
}

// FPSCR with its summaries recomputed: VX = any VX* bit, FEX = any exception whose enable is on
inline constexpr u32 ExceptionSummary(u32 fpscr)
{
  fpscr = (fpscr & FPSCR_VX_ANY) ? (fpscr | FPSCR_VX) : (fpscr & ~FPSCR_VX);
  fpscr = ((fpscr >> 22) & (fpscr & FPSCR_ANY_E)) ? (fpscr | FPSCR_FEX) : (fpscr & ~FPSCR_FEX);
  return fpscr;
}

// FPSCR after exception bit(s) `mask` are raised: FX when one of them is new, the bits, then
// the summaries (no program exception here)
inline constexpr u32 SetException(u32 fpscr, u32 mask)
{
  if ((fpscr & mask) != mask)
    fpscr |= FPSCR_FX;
  fpscr |= mask;
  return ExceptionSummary(fpscr);
}

// ---------------------------------------------------------------------------------------------
// The single-precision fused multiply-add rule of the Gekko (fmadds, fmsubs, fnmadds, fnmsubs and
// the paired-single multiply-adds). Moved unchanged from Dolphin's interpreter (Core/PowerPC/
// Interpreter/Interpreter_FPUtils.h: Force25Bit and the single-precision path of NI_madd_msub;
// the reasoning behind the tie correction is documented there) for C1f (2026-12), so the ported
// interpreter and the recompiled code (runtime/cpu/ppc_context.h ppc_madd_single /
// ppc_msub_single) use one definition. NaN selection, exception flags and FPSCR updates stay with
// the callers.
//
// The fused multiply-add primitive is FLOATRULES_FMA(x, y, z) = x * y + z rounded once. An
// includer may define it before including this header (the game's library, which has no C
// library, maps it to the program's fma through the host table); by default it is the compiler
// builtin.
#ifndef FLOATRULES_FMA
#define FLOATRULES_FMA(x, y, z) __builtin_fma((x), (y), (z))
#endif

// frC as the Gekko's single-precision multiply sees it: rounded to a 25-bit significand (ties
// away from zero, whatever the rounding mode), the exponent kept; subnormals are rounded at
// their own leading bit.
inline double Force25Bit(double d)
{
  using s64 = __INT64_TYPE__;
  u64 integral = __builtin_bit_cast(u64, d);

  u64 exponent = integral & DOUBLE_EXP;
  u64 fraction = integral & DOUBLE_FRAC;

  if (exponent == 0 && fraction != 0)
  {
    // Subnormals get "normalized" before they're rounded
    // In the end, this practically just means that the rounding is
    // at a different bit

    s64 keep_mask = 0xFFFFFFFFF8000000LL;
    u64 round = 0x8000000;

    // Shift the mask and rounding bit to the right until
    // the fraction is "normal"
    // That is to say shifting it until the MSB of the fraction
    // would escape into the exponent
    u32 shift = __builtin_clzll(fraction) - (63 - 52);
    keep_mask >>= shift;
    round >>= shift;

    // Round using these shifted values
    integral = (integral & keep_mask) + (integral & round);
  }
  else
  {
    integral = (integral & 0xFFFFFFFFF8000000ULL) + (integral & 0x8000000);
  }

  return __builtin_bit_cast(double, integral);
}

// a * c + b (subtract = false) or a * c - b (subtract = true) as the Gekko's single-precision
// fused multiply-add computes it: c through Force25Bit, then one fused multiply-add whose result
// is corrected so that the later rounding to single precision rounds only once. Returns the
// double that the caller rounds to single. NaN inputs give a NaN (the caller picks which one).
inline double MaddMsubSingle(double a, double c, double b, bool subtract)
{
  double value;

  // For single precision inputs, we never actually cast to a float -- we instead compute the
  // result using a 64-bit FMA, and if the bits end up being an even tie when converting to
  // a float, we approximate (for single-precision-only inputs this will be exact) the
  // amount rounded by the FMA, and use that to manually fix which direction we round!
  // We of course still properly round `c` first, though.
  const double c_round = Force25Bit(c);

  // First, we compute the 64-bit FMA forwards
  const double b_sign = subtract ? -b : b;
  value = FLOATRULES_FMA(a, c_round, b_sign);

  // We then check if we're currently tying in rounding direction
  const u64 result_bits = __builtin_bit_cast(u64, value);

  // The mask of the `d` bits as shown in the comments of Dolphin's NI_madd_msub
  const u64 D_MASK = 0x000000001fffffff;
  // The mask of `d` which would force a tie to even, which is the only case where there
  // can be potentially be differences compared to just casting to an f32 directly.
  const u64 EVEN_TIE = 0x0000000010000000;

  // Because we check this entire mask which includes a 1 bit, we can be sure that
  // if this result passes, the input is not an infinity that would become a NaN.
  // If we had only checked for a subset of these bits (e.g. only checking if the last
  // one was 0), we would have needed to also check if the exponent was all ones.
  if ((result_bits & D_MASK) == EVEN_TIE)
  {
    // Because we have a tie, we now compute any error in the FMA calculation
    // via an error-free transformation (Ole Møller's 2Sum algorithm), with a * c_round taken
    // as one operand so an FMA computes it exactly (see Dolphin's NI_madd_msub for the steps
    // and why the sign of `error` is right).
    const double a_prime = b_sign - value;
    const double b_prime = value + a_prime;
    const double delta_a = FLOATRULES_FMA(a, c_round, a_prime);
    const double delta_b = b_sign - b_prime;
    const double error = delta_a + delta_b;

    // This "error" value represents the number such that `value - error == exact_result`.
    if (error != 0.0)
    {
      // Because the error is nonzero here, we actually do need to round a specific direction
      // and don't want to just tie to even! (The result is not cast to float here: the
      // instructions do that on their own afterwards.)
      if ((error > 0.0) == (value > 0.0))
        value = __builtin_bit_cast(double, result_bits + 1);  // Tie is too small, round up.
      else
        value = __builtin_bit_cast(double, result_bits - 1);  // Tie is too large, round down.
    }
  }
  return value;
}

}  // namespace FloatRules
