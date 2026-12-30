// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: the PS3's SPU, exact sums and the final step to a floating-point number, in whole numbers only.
// Nothing here uses the host's floating point, so rounding mode, tiny numbers and fused multiply-add of the host don't matter.
#pragma once

#include <bit>
#include <cstdint>

namespace ps3::spu::exact {

__extension__ typedef unsigned __int128 Wide;

template <class M>
inline constexpr int kBits = static_cast<int>(sizeof(M) * 8);

constexpr int topBit(std::uint64_t v) { return 63 - std::countl_zero(v); }
constexpr int topBit(Wide v) {
  const auto high = static_cast<std::uint64_t>(v >> 64);
  return high != 0 ? 64 + topBit(high) : topBit(static_cast<std::uint64_t>(v));
}

// (-1)^negative * (size + a bit more, less than 1, if `more`) * 2^exponent
template <class M>
struct Number {
  bool negative;
  int exponent;
  M size;
  bool more = false;
};

// a + b. Both must have more == false and leave a quarter of M free: at most 48 of 64, or 107 of 128 bits.
// Both sizes get their top bit at the second highest place. The smaller is moved down to the larger's exponent; what falls off is
// remembered as `more`. For a difference one unit is borrowed for it, so size is the exact result rounded down and `more` says
// that it was not whole. If something fell off, the smaller was moved by more than the free places, so at most one
// leading bit is lost, and far more bits remain than either format keeps.
template <class M>
constexpr Number<M> sum(Number<M> a, Number<M> b) {
  if (b.size == 0) return a;
  if (a.size == 0) return b;
  const auto raise = [](Number<M>& n) {
    const int places = kBits<M> - 2 - topBit(n.size);
    n.size <<= places;
    n.exponent -= places;
  };
  raise(a);
  raise(b);
  if (a.exponent < b.exponent || (a.exponent == b.exponent && a.size < b.size)) {
    const Number<M> t = a;
    a = b;
    b = t;
  }
  const int distance = a.exponent - b.exponent;
  M small = 0;
  if (distance < kBits<M>) {
    small = b.size >> distance;
    a.more = (small << distance) != b.size;
  } else {
    a.more = true;
  }
  if (a.negative == b.negative) {
    a.size += small;
  } else {
    a.size -= small;
    if (a.more) a.size -= 1;
  }
  return a;
}

// Single precision, 9.1: cut off towards zero, no infinity, results too small or zero are +0.
struct SingleResult {
  std::uint32_t bits;
  bool overflow;   // the exact value lies above the largest number
  bool underflow;  // the exact value is not zero, but below the smallest number
};

inline constexpr std::uint32_t kSingleLargest = 0x7fffffff;

template <class M>
constexpr SingleResult cutToSingle(const Number<M>& n) {
  if (n.size == 0) return {0, false, false};
  const std::uint32_t sign = n.negative ? 0x80000000u : 0u;
  const int top = topBit(n.size);
  const int exponent = top + n.exponent;
  if (exponent > 128) return {sign | kSingleLargest, true, false};
  if (exponent < -126) return {0, false, true};
  std::uint32_t kept;
  bool lost = n.more;
  if (top > 23) {
    const M shifted = n.size >> (top - 23);
    lost = lost || (shifted << (top - 23)) != n.size;
    kept = static_cast<std::uint32_t>(shifted);
  } else {
    kept = static_cast<std::uint32_t>(n.size << (23 - top));
  }
  return {sign | (static_cast<std::uint32_t>(exponent + 127) << 23) | (kept & 0x7fffff),
          exponent == 128 && kept == 0xffffff && lost, false};
}

// IEEE formats, 9.2.
enum class Rounding : std::uint8_t { NearestEven = 0, TowardZero = 1, Up = 2, Down = 3 };  // FPSCR's own numbers (p.200)

struct IeeeResult {
  std::uint64_t bits;
  bool overflow;
  bool underflow;  // tiny before rounding, and not exact (p.199)
  bool inexact;
};

template <int FractionBits, int LargestExponent>
struct IeeeFormat {
  static constexpr int kFraction = FractionBits;
  static constexpr int kLargest = LargestExponent;
  static constexpr int kSmallest = 1 - LargestExponent;
  static constexpr std::uint64_t kInfinity = static_cast<std::uint64_t>(2 * LargestExponent + 1) << FractionBits;
  static constexpr std::uint64_t kSign = (kInfinity + (std::uint64_t{1} << FractionBits));
};
using DoubleFormat = IeeeFormat<52, 1023>;
using SingleFormat = IeeeFormat<23, 127>;

// n.size must not be zero.
template <class Format, class M>
constexpr IeeeResult roundTo(const Number<M>& n, Rounding mode) {
  const std::uint64_t sign = n.negative ? Format::kSign : 0;
  const int exponent = topBit(n.size) + n.exponent;
  const bool tiny = exponent < Format::kSmallest;
  // The value of the result's last place is 2^last.
  const int last = (tiny ? Format::kSmallest : exponent) - Format::kFraction;
  const int away = last - n.exponent;

  std::uint64_t kept;
  bool half = false, below = n.more;
  if (away <= 0) {
    kept = static_cast<std::uint64_t>(n.size << -away);
  } else if (away > kBits<M>) {
    kept = 0;
    below = true;
  } else {
    const M upper = n.size >> (away - 1);  // with the first bit that is dropped
    half = (upper & 1) != 0;
    kept = static_cast<std::uint64_t>(upper >> 1);
    below = below || (upper << (away - 1)) != n.size;
  }
  const bool inexact = half || below;

  bool up = false;
  switch (mode) {
    case Rounding::NearestEven: up = half && (below || (kept & 1) != 0); break;
    case Rounding::TowardZero: break;
    case Rounding::Up: up = inexact && !n.negative; break;
    case Rounding::Down: up = inexact && n.negative; break;
  }
  if (up) ++kept;

  // kept still has its leading bit, which adds one to the exponent field; so does a carry out of the fraction.
  const int field = tiny ? 0 : exponent + Format::kLargest - 1;
  const std::uint64_t bits = (static_cast<std::uint64_t>(field) << Format::kFraction) + kept;
  if (bits >= Format::kInfinity) {
    const bool toInfinity = mode == Rounding::NearestEven || (mode == Rounding::Up && !n.negative) ||
                            (mode == Rounding::Down && n.negative);
    return {sign | (toInfinity ? Format::kInfinity : Format::kInfinity - 1), true, false, true};
  }
  return {sign | bits, false, tiny && inexact, inexact};
}

}  // namespace ps3::spu::exact
