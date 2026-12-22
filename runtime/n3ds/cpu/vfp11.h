// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The arithmetic of the 3DS's floating-point unit (VFPv2), in whole numbers only.
//
// Why not simply use the PC's floating point? Three things differ and show up in games: a 3DS
// thread starts in "round towards zero" with denormals flushed to zero, NaNs come out in ARM's
// form, and FPSCR collects exception flags by ARM's rules. Worked out in integers, the result is
// the same bits on every PC and phone. It is slow; it is the reference. Compiled game code will
// use the host's own instructions, set to the same rounding, wherever those give the same bits,
// and is checked against this.
//
// Written from the ARM Architecture Reference Manual's description of the operations. Values are
// passed as their bit patterns: uint32_t single, uint64_t double.
#include <cstdint>

namespace n3ds::vfp
{
// FPSCR bits
constexpr uint32_t kInvalid = 1u << 0, kDivideByZero = 1u << 1, kOverflow = 1u << 2, kUnderflow = 1u << 3,
                   kInexact = 1u << 4, kInputDenormal = 1u << 7;
constexpr uint32_t kFlushToZero = 1u << 24, kDefaultNan = 1u << 25;
constexpr uint32_t kFlagsMask = 0xF0000000;      // N Z C V of the last comparison
constexpr uint32_t kFpscrWritable = 0xF3F79F9F;  // the bits that exist

enum class Round : uint8_t { Nearest = 0, Up = 1, Down = 2, Zero = 3 };   // (FPSCR bits 23-22)
inline Round RoundingMode(uint32_t fpscr) { return (Round)(fpscr >> 22 & 3); }

// Each function reads the modes from fpscr and adds its exception flags to it.
template <class Bits> Bits Add(Bits a, Bits b, uint32_t& fpscr);
template <class Bits> Bits Sub(Bits a, Bits b, uint32_t& fpscr);
template <class Bits> Bits Mul(Bits a, Bits b, uint32_t& fpscr);
template <class Bits> Bits Div(Bits a, Bits b, uint32_t& fpscr);
template <class Bits> Bits Sqrt(Bits a, uint32_t& fpscr);
// The sign bit only, even of a NaN: no rounding, no flags
template <class Bits> constexpr Bits Neg(Bits a) { return a ^ (Bits)((Bits)1 << (sizeof(Bits) * 8 - 1)); }
template <class Bits> constexpr Bits Abs(Bits a) { return a & (Bits) ~((Bits)1 << (sizeof(Bits) * 8 - 1)); }

// Compares and returns the N Z C V bits (31-28). withSignal (FCMPE): any NaN is an invalid
// operation; without it (FCMP) only a signalling one.
template <class Bits> uint32_t Compare(Bits a, Bits b, bool withSignal, uint32_t& fpscr);

// To a 32-bit integer; a value that doesn't fit gives the nearest one that does, NaN gives 0
template <class Bits> uint32_t ToInt(Bits a, bool isSigned, Round mode, uint32_t& fpscr);
template <class Bits> Bits FromInt(uint32_t a, bool isSigned, uint32_t& fpscr);
uint64_t SingleToDouble(uint32_t a, uint32_t& fpscr);
uint32_t DoubleToSingle(uint64_t a, uint32_t& fpscr);
}   // namespace n3ds::vfp
