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

}  // namespace FloatRules
