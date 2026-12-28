// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: the PS3's SPU, one 128-bit register.
// Written from "SPU Instruction Set Architecture" v1.2 only; p.N in these files is a page of it.
#pragma once

#include <cstdint>

namespace ps3::spu {

// The document numbers everything from the left: byte 0, halfword 0, word 0 and doubleword 0 hold the most significant part,
// and are the first in memory. Word 0 is also the "preferred slot" for single values and addresses (p.28).
// The words are kept as ordinary host numbers; the accessors below give the console's numbering on every host.
struct Quad {
  std::uint32_t word[4];

  constexpr std::uint32_t half(int i) const { return (word[i >> 1] >> (16 - 16 * (i & 1))) & 0xffffu; }
  constexpr std::uint32_t byte(int i) const { return (word[i >> 2] >> (24 - 8 * (i & 3))) & 0xffu; }
  constexpr std::uint64_t dword(int i) const { return std::uint64_t{word[2 * i]} << 32 | word[2 * i + 1]; }

  friend constexpr bool operator==(const Quad&, const Quad&) = default;
};

constexpr Quad quadFromDwords(std::uint64_t left, std::uint64_t right) {
  return {{static_cast<std::uint32_t>(left >> 32), static_cast<std::uint32_t>(left),
           static_cast<std::uint32_t>(right >> 32), static_cast<std::uint32_t>(right)}};
}

// A value in the preferred slot, the other three words zero.
constexpr Quad quadFromPreferred(std::uint32_t value) { return {{value, 0, 0, 0}}; }

constexpr std::int32_t signedByte(std::uint32_t v) { return static_cast<std::int8_t>(v); }
constexpr std::int32_t signedHalf(std::uint32_t v) { return static_cast<std::int16_t>(v); }
constexpr std::int32_t signedWord(std::uint32_t v) { return static_cast<std::int32_t>(v); }

// Build a register from one calculation per slot; f gets the slot's number and its low bits are kept.
template <class F>
constexpr Quad eachWord(F f) {
  return {{f(0), f(1), f(2), f(3)}};
}

template <class F>
constexpr Quad eachHalf(F f) {
  return eachWord([&](int i) { return (f(2 * i) & 0xffffu) << 16 | (f(2 * i + 1) & 0xffffu); });
}

template <class F>
constexpr Quad eachByte(F f) {
  return eachWord([&](int i) {
    return (f(4 * i) & 0xffu) << 24 | (f(4 * i + 1) & 0xffu) << 16 | (f(4 * i + 2) & 0xffu) << 8 | (f(4 * i + 3) & 0xffu);
  });
}

// "All ones or all zeros", cut to the slot's width by the builders above.
constexpr std::uint32_t maskIf(bool condition) { return condition ? 0xffffffffu : 0u; }

// The whole register moved by 0 to 127 bits; what comes in is zero.
constexpr Quad shiftLeft(const Quad& q, unsigned bits) {
  std::uint64_t left = q.dword(0), right = q.dword(1);
  if (bits >= 64) {
    left = right;
    right = 0;
    bits -= 64;
  }
  if (bits != 0) {
    left = left << bits | right >> (64 - bits);
    right <<= bits;
  }
  return quadFromDwords(left, right);
}

constexpr Quad shiftRight(const Quad& q, unsigned bits) {
  std::uint64_t left = q.dword(0), right = q.dword(1);
  if (bits >= 64) {
    right = left;
    left = 0;
    bits -= 64;
  }
  if (bits != 0) {
    right = right >> bits | left << (64 - bits);
    left >>= bits;
  }
  return quadFromDwords(left, right);
}

constexpr Quad rotateLeft(const Quad& q, unsigned bits) {
  if (bits == 0) return q;
  const Quad high = shiftLeft(q, bits), low = shiftRight(q, 128 - bits);
  return eachWord([&](int i) { return high.word[i] | low.word[i]; });
}

}  // namespace ps3::spu
