// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The program's own fused multiply-add: x * y + z with one rounding, the same bits on every
// machine. Every fused multiply-add the program computes goes through it:
// - a "plain" game library's (ppc_context.h ppc_fused_step hands the cases it can't do inline
//   to the program's table entry fma_, game_dll.cpp),
// - the interpreter's double fmadd family (Interpreter_FPUtils.h NI_madd_msub),
// - the shared single-precision rule FloatRules::MaddMsubSingle, through FLOATRULES_FMA below.
// The program's build includes this header first in every C++ file (CMakeLists.txt: /FI or
// -include for the RecompArch target), so FloatRules.h, whichever header includes it first,
// always takes the FLOATRULES_FMA defined here: every file then compiles one and the same
// MaddMsubSingle. (A game's library defines FLOATRULES_FMA itself, in ppc_context.h, and never
// sees this header.)
//
// Why not just the C library's fma: on x86-64 it is one FMA3 instruction where the processor has
// FMA3, and a software routine where it hasn't. Windows' software routine (its C library's,
// _set_FMA3_enable(0) forces it on any PC) gets one case wrong: when x * y is not zero but so
// small that the result rounds to zero (|x * y| below half the smallest double, about 2.5e-324)
// and z is +0, it returns +0, where the FMA3 instruction, ARM64 and glibc's software fma return
// -0 for a negative product. (C1f Fable review, finding 1: 77,160 of 24 million test cases, all
// of this one kind; toolbox tools\recomparch\review\soft_fma_vs_hw.cpp.)
//
// Why the fix-up below is right (IEEE 754, the host rounds to nearest: the program never changes
// the rounding mode): when z is a zero, x * y + z is exactly x * y for every x and y that are
// both non-zero and finite, and that exact value is not zero. A result that rounds to zero then
// keeps the sign of the exact value, which is the sign of x * y: negative exactly when x and y
// have different signs. So for a zero result with z zero and x, y non-zero, the sign is known
// without the routine. (x or y infinite or NaN never gives a zero result, so those never reach
// the fix-up; x or y zero is left to the routine, which gets the sum of two zeros right.) Every
// other result is returned as the routine gives it, so where the routine was already right, on
// every machine, nothing changes: the fix-up only ever replaces a wrong sign by the right one.
// Its cost: one compare of the result with zero, almost never taken.
#define RECOMP_HOST_FMA_H 1

#ifndef PPC_GAME_DLL   // (the program's side only: a game's library has its own, ppc_fused_step)
#include <cmath>

inline double Recomp_FusedMultiplyAdd(double x, double y, double z)
{
#if defined(__aarch64__)
    // (every ARMv8 processor fuses in hardware: one instruction, nothing to fix)
    return __builtin_fma(x, y, z);
#else
    const double r = std::fma(x, y, z);
    if (r == 0.0 && z == 0.0 && x != 0.0 && y != 0.0) [[unlikely]]
        return std::signbit(x) != std::signbit(y) ? -0.0 : 0.0;
    return r;
#endif
}

#ifdef FLOATRULES_FMA
#error "runtime/cpu/interp/FloatRules.h was included before runtime/cpu/host_fma.h: the build must include host_fma.h first (CMakeLists.txt)"
#endif
#define FLOATRULES_FMA(x, y, z) Recomp_FusedMultiplyAdd((x), (y), (z))
#endif
