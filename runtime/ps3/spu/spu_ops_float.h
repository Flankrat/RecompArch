// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: the PS3's SPU, chapter 9: floating point. Single precision is not IEEE (9.1), double precision is (9.2).
#pragma once

#include "exact_number.h"
#include "spu_estimates.h"
#include "spu_state.h"

namespace ps3::spu {

namespace detail {
// FPSCR (pp.200-201). Word i holds single precision's flags for word slot i; words 1 and 2 also hold double precision's flags for
// doubleword 0 and 1; word 0 holds the two rounding modes; word 3 the divide-by-zero flags of the estimate instructions.
inline constexpr std::uint32_t kSingleOverflow = 4, kSingleUnderflow = 2, kSingleDifferent = 1;
inline constexpr std::uint32_t kDoubleOverflow = 1u << 13, kDoubleUnderflow = 1u << 12, kDoubleInexact = 1u << 11, kDoubleInvalid = 1u << 10;
inline constexpr std::uint32_t kDoubleNan = 1u << 9, kDoubleDenormal = 1u << 8;  // an operand was one, and IEEE could want another result
inline constexpr std::uint32_t kDivideByZero = 1u << 11;                         // word slot 0; the next slots' bits follow to the right
inline constexpr Quad kStatusUsed{{0x00000f07, 0x00003f07, 0x00003f07, 0x00000f07}};

constexpr exact::Rounding roundingOf(const Quad& status, int slot) {
  return static_cast<exact::Rounding>(status.word[0] >> (10 - 2 * slot) & 3);
}

// ---- single precision ----
constexpr std::uint32_t singleExponent(std::uint32_t v) { return v >> 23 & 255; }

// An exponent of zero means zero, whatever the fraction; 255 is an exponent like any other.
constexpr exact::Number<std::uint64_t> singleNumber(std::uint32_t v) {
  const std::uint32_t exponent = singleExponent(v);
  return {v >> 31 != 0, static_cast<int>(exponent) - 150, exponent == 0 ? 0 : std::uint64_t{(v & 0x7fffff) | 0x800000}};
}
constexpr exact::Number<std::uint64_t> product(const exact::Number<std::uint64_t>& a, const exact::Number<std::uint64_t>& b) {
  return {a.negative != b.negative, a.exponent + b.exponent, a.size * b.size};
}
constexpr exact::Number<std::uint64_t> negated(exact::Number<std::uint64_t> n) {
  n.negative = !n.negative;
  return n;
}

// "DIFF": the result may differ from an IEEE machine's (p.196).
constexpr bool unusualSingle(std::uint32_t v) {
  return singleExponent(v) == 255 || (singleExponent(v) == 0 && (v & 0x7fffff) != 0);
}

inline std::uint32_t finishSingle(Spu& spu, int slot, const exact::Number<std::uint64_t>& n, bool unusualInput) {
  const exact::SingleResult r = exact::cutToSingle(n);
  const bool different = unusualInput || r.underflow || singleExponent(r.bits) == 255;
  spu.floatStatus.word[slot] |= (r.overflow ? kSingleOverflow : 0) | (r.underflow ? kSingleUnderflow : 0) | (different ? kSingleDifferent : 0);
  return r.bits;
}

// A number whose order as a whole number is the order of the single-precision values; both zeros are 0.
constexpr std::int32_t singleSize(std::uint32_t v) { return singleExponent(v) == 0 ? 0 : static_cast<std::int32_t>(v & 0x7fffffff); }
constexpr std::int32_t singleOrder(std::uint32_t v) { return v >> 31 != 0 ? -singleSize(v) : singleSize(v); }
}  // namespace detail

#define PS3_SPU_SINGLE2(name, expression)                                                                   \
  inline Answer op_##name(Spu& spu, std::uint32_t word) {                                                   \
    const Fields f{word};                                                                                   \
    const Quad a = spu.reg[f.ra()], b = spu.reg[f.rb()];                                                    \
    spu.reg[f.rt()] = eachWord([&](int i) {                                                                 \
      const auto x = detail::singleNumber(a.word[i]), y = detail::singleNumber(b.word[i]);                  \
      return detail::finishSingle(spu, i, expression,                                                       \
                                  detail::unusualSingle(a.word[i]) || detail::unusualSingle(b.word[i]));    \
    });                                                                                                     \
    return {};                                                                                              \
  }
PS3_SPU_SINGLE2(fa, exact::sum(x, y))
PS3_SPU_SINGLE2(fs, exact::sum(x, detail::negated(y)))
PS3_SPU_SINGLE2(fm, detail::product(x, y))
#undef PS3_SPU_SINGLE2

// The product is exact; only the sum is cut off (p.208).
#define PS3_SPU_SINGLE3(name, expression)                                                                   \
  inline Answer op_##name(Spu& spu, std::uint32_t word) {                                                   \
    const Fields f{word};                                                                                   \
    const Quad a = spu.reg[f.ra()], b = spu.reg[f.rb()], c = spu.reg[f.rc()];                               \
    spu.reg[f.rt4()] = eachWord([&](int i) {                                                                \
      const auto p = detail::product(detail::singleNumber(a.word[i]), detail::singleNumber(b.word[i]));     \
      const auto z = detail::singleNumber(c.word[i]);                                                       \
      return detail::finishSingle(spu, i, expression,                                                       \
                                  detail::unusualSingle(a.word[i]) || detail::unusualSingle(b.word[i]) ||   \
                                      detail::unusualSingle(c.word[i]));                                    \
    });                                                                                                     \
    return {};                                                                                              \
  }
PS3_SPU_SINGLE3(fma, exact::sum(p, z))
PS3_SPU_SINGLE3(fnms, exact::sum(detail::negated(p), z))
PS3_SPU_SINGLE3(fms, exact::sum(p, detail::negated(z)))
#undef PS3_SPU_SINGLE3

// The estimates (pp.215-218). Their numbers are our own (spu_estimates.h): the document has no table. Their only flag is
// divide-by-zero, for each slot whose exponent is 0, so also for a number that merely counts as zero (9.1, table 9-2).
namespace detail {
template <std::uint32_t (*kEstimate)(std::uint32_t)>
inline Answer estimate(Spu& spu, std::uint32_t word) {
  const Fields f{word};
  const Quad a = spu.reg[f.ra()];
  for (int i = 0; i < 4; ++i) {
    if (singleExponent(a.word[i]) == 0) spu.floatStatus.word[3] |= kDivideByZero >> i;
  }
  spu.reg[f.rt()] = eachWord([&](int i) { return kEstimate(a.word[i]); });
  return {};
}
}  // namespace detail
inline Answer op_frest(Spu& spu, std::uint32_t word) { return detail::estimate<detail::Reciprocal>(spu, word); }
inline Answer op_frsqest(Spu& spu, std::uint32_t word) { return detail::estimate<detail::ReciprocalRoot>(spu, word); }

// Interpolate (p.219). RB is in the estimates' own form: sign, exponent, 13 bits of base, 10 bits of step.
// Result: (1.base - 0.000step * 0.Y) * 2^(exponent - 127) with RB's sign; Y is the last 19 bits of RA.
// An exponent of 0 in RB counts as zero, as for every operand (9.1): the slot's result is +0. Nothing was too small then, so there is
// no underflow; "different" follows from the operands alone. Each slot has its own flags, whatever the others hold.
inline Answer op_fi(Spu& spu, std::uint32_t word) {
  const Fields f{word};
  const Quad a = spu.reg[f.ra()], b = spu.reg[f.rb()];
  spu.reg[f.rt()] = eachWord([&](int i) {
    const std::uint32_t estimate = b.word[i];
    const bool zero = detail::singleExponent(estimate) == 0;
    const std::uint64_t base = (estimate >> 10 & 0x1fff) | 0x2000;  // in units of 2^-13
    const std::uint64_t step = estimate & 0x3ff;                    // in units of 2^-13
    const std::uint64_t y = a.word[i] & 0x7ffff;                    // in units of 2^-19
    const exact::Number<std::uint64_t> n{estimate >> 31 != 0, static_cast<int>(detail::singleExponent(estimate)) - 127 - 32,
                                         zero ? 0 : (base << 19) - step * y};
    return detail::finishSingle(spu, i, n, detail::unusualSingle(a.word[i]) || detail::unusualSingle(estimate));
  });
  return {};
}

// Whole number / 2^(155 - I8). A scale outside 0 to 127 is undefined (pp.220, 222).
namespace detail {
template <bool kSigned>
inline Answer toSingle(Spu& spu, std::uint32_t word) {
  const Fields f{word};
  const int scale = 155 - static_cast<int>(f.i8());
  if (scale < 0 || scale > 127) return {Outcome::NotImplemented};
  const Quad a = spu.reg[f.ra()];
  spu.reg[f.rt()] = eachWord([&](int i) {
    const std::uint32_t v = a.word[i];
    const bool negative = kSigned && v >> 31 != 0;
    return finishSingle(spu, i, exact::Number<std::uint64_t>{negative, -scale, negative ? 0 - v : v}, false);
  });
  return {};
}

// Single * 2^(173 - I8), cut off to a whole number, then held inside the target's range (pp.221, 223). No flags (table 9-2).
template <bool kSigned>
constexpr std::uint32_t wholeFromSingle(std::uint32_t v, int scale) {
  const exact::Number<std::uint64_t> n = singleNumber(v);
  const int places = n.exponent + scale;
  std::uint64_t size = 0;
  if (places >= 9) {
    size = n.size != 0 ? ~std::uint64_t{0} : 0;  // 2^32 or more
  } else if (places >= 0) {
    size = n.size << places;
  } else if (places > -24) {
    size = n.size >> -places;
  }
  if (!kSigned) return n.negative ? 0 : size > 0xffffffffu ? 0xffffffffu : static_cast<std::uint32_t>(size);
  if (n.negative) return size > 0x80000000u ? 0x80000000u : 0 - static_cast<std::uint32_t>(size);
  return size > 0x7fffffffu ? 0x7fffffffu : static_cast<std::uint32_t>(size);
}
template <bool kSigned>
inline Answer toWhole(Spu& spu, std::uint32_t word) {
  const Fields f{word};
  const int scale = 173 - static_cast<int>(f.i8());
  if (scale < 0 || scale > 127) return {Outcome::NotImplemented};
  const Quad a = spu.reg[f.ra()];
  spu.reg[f.rt()] = eachWord([&](int i) { return wholeFromSingle<kSigned>(a.word[i], scale); });
  return {};
}
}  // namespace detail
inline Answer op_csflt(Spu& spu, std::uint32_t word) { return detail::toSingle<true>(spu, word); }
inline Answer op_cuflt(Spu& spu, std::uint32_t word) { return detail::toSingle<false>(spu, word); }
inline Answer op_cflts(Spu& spu, std::uint32_t word) { return detail::toWhole<true>(spu, word); }
inline Answer op_cfltu(Spu& spu, std::uint32_t word) { return detail::toWhole<false>(spu, word); }

#define PS3_SPU_SINGLE_COMPARE(name, order, sign)                                                                   \
  PS3_SPU_OPERATION op_##name(Spu& spu, std::uint32_t word) {                                                       \
    const Fields f{word};                                                                                           \
    const Quad a = spu.reg[f.ra()], b = spu.reg[f.rb()];                                                            \
    spu.reg[f.rt()] = eachWord([&](int i) { return maskIf(detail::order(a.word[i]) sign detail::order(b.word[i])); }); \
    return {};                                                                                                      \
  }
PS3_SPU_SINGLE_COMPARE(fceq, singleOrder, ==)
PS3_SPU_SINGLE_COMPARE(fcmeq, singleSize, ==)
PS3_SPU_SINGLE_COMPARE(fcgt, singleOrder, >)
PS3_SPU_SINGLE_COMPARE(fcmgt, singleSize, >)
#undef PS3_SPU_SINGLE_COMPARE

PS3_SPU_OPERATION op_fscrwr(Spu& spu, std::uint32_t word) {
  const Quad a = spu.reg[Fields{word}.ra()];
  spu.floatStatus = eachWord([&](int i) { return a.word[i] & detail::kStatusUsed.word[i]; });
  return {};
}
PS3_SPU_OPERATION op_fscrrd(Spu& spu, std::uint32_t word) {
  spu.reg[Fields{word}.rt()] = spu.floatStatus;
  return {};
}

// ---- double precision ----
namespace detail {
inline constexpr std::uint64_t kDoubleSign = 1ull << 63, kDoubleInfinity = 0x7ffull << 52, kDefaultNan = 0x7ff8ull << 48;
inline constexpr std::uint32_t kDefaultSingleNan = 0x7fc00000;

constexpr bool isNan(std::uint64_t v) { return (v & ~kDoubleSign) > kDoubleInfinity; }
constexpr bool isInfinite(std::uint64_t v) { return (v & ~kDoubleSign) == kDoubleInfinity; }
constexpr bool isZero(std::uint64_t v) { return (v & ~kDoubleSign) == 0; }
constexpr bool isDenormal(std::uint64_t v) { return (v & kDoubleInfinity) == 0 && !isZero(v); }

// The document lets an implementation choose what it does with two kinds of operands, and demands a flag for each choice that differs
// from IEEE (pp.197 to 199). Chosen here:
// - Not a number: the result is the default one, 7ff8000000000000, with the flag NaN; a signaling one is invalid as well.
// - Denormal: a zero of the same sign takes its place before anything is calculated, with the flag DENORM. So infinity times a
//   denormal is infinity times zero.
// It is done for each doubleword alone. Compiled programs often leave waste in the half they don't use, which must not
// spoil the other.
constexpr std::uint32_t operandFlags(std::uint64_t v) {
  if (isDenormal(v)) return kDoubleDenormal;
  if (!isNan(v)) return 0;
  return kDoubleNan | ((v >> 51 & 1) == 0 ? kDoubleInvalid : 0);
}
constexpr std::uint64_t withoutDenormal(std::uint64_t v) { return isDenormal(v) ? v & kDoubleSign : v; }

// One operand, or an exact product: infinite, or a number (size 0 for a zero, which has a sign here).
struct Term {
  exact::Number<exact::Wide> number;
  bool infinite;
};
constexpr Term termOf(std::uint64_t operand) {
  const std::uint64_t v = withoutDenormal(operand);
  const int exponent = static_cast<int>(v >> 52 & 0x7ff);
  const std::uint64_t size = isZero(v) ? 0 : (v & 0xfffffffffffffull) | 1ull << 52;
  return {{v >> 63 != 0, exponent - 1075, size}, isInfinite(v)};
}
constexpr Term negated(Term t) {
  t.number.negative = !t.number.negative;
  return t;
}

struct DoubleResult {
  std::uint64_t bits;
  std::uint32_t flags;
};
inline constexpr DoubleResult kInvalidResult{kDefaultNan, kDoubleInvalid};

constexpr std::uint32_t flagsOf(const exact::IeeeResult& r) {
  return (r.overflow ? kDoubleOverflow : 0) | (r.underflow ? kDoubleUnderflow : 0) | (r.inexact ? kDoubleInexact : 0);
}
constexpr DoubleResult finishDouble(const Term& t, exact::Rounding mode) {
  const std::uint64_t sign = t.number.negative ? kDoubleSign : 0;
  if (t.infinite) return {sign | kDoubleInfinity, 0};
  if (t.number.size == 0) return {sign, 0};
  const exact::IeeeResult r = exact::roundTo<exact::DoubleFormat>(t.number, mode);
  return {r.bits, flagsOf(r)};
}

constexpr DoubleResult addDouble(const Term& a, const Term& b, exact::Rounding mode) {
  if (a.infinite && b.infinite && a.number.negative != b.number.negative) return kInvalidResult;
  if (a.infinite || b.infinite) return finishDouble(a.infinite ? a : b, mode);
  Term t{exact::sum(a.number, b.number), false};
  // An exact zero from different signs is +0, or -0 when rounding down (IEEE 754).
  if (t.number.size == 0 && a.number.negative != b.number.negative) t.number.negative = mode == exact::Rounding::Down;
  return finishDouble(t, mode);
}

// Infinity times zero has no value: the caller asks first.
constexpr bool invalidProduct(const Term& a, const Term& b) {
  return (a.infinite && b.number.size == 0) || (b.infinite && a.number.size == 0);
}
constexpr Term product(const Term& a, const Term& b) {
  return {{a.number.negative != b.number.negative, a.number.exponent + b.number.exponent, a.number.size * b.number.size},
          a.infinite || b.infinite};
}

// The result with the operands' own flags; if one of them is not a number, the default one in place of the result.
constexpr DoubleResult withOperands(DoubleResult r, std::uint32_t flags) {
  if ((flags & kDoubleNan) != 0) return {kDefaultNan, flags};
  return {r.bits, r.flags | flags};
}

// Runs one calculation per doubleword.
template <class Calculate>
inline Answer eachDouble(Spu& spu, unsigned target, Calculate calculate) {
  const DoubleResult left = calculate(0, roundingOf(spu.floatStatus, 0));
  const DoubleResult right = calculate(1, roundingOf(spu.floatStatus, 1));
  spu.floatStatus.word[1] |= left.flags;
  spu.floatStatus.word[2] |= right.flags;
  spu.reg[target] = quadFromDwords(left.bits, right.bits);
  return {};
}

// RA * RB, plus or minus RT, then possibly the other sign: rounded first, then turned; a NaN keeps its sign (pp.209-214).
template <bool kMinus, bool kTurn>
inline Answer multiplyAdd(Spu& spu, std::uint32_t word) {
  const Fields f{word};
  const Quad a = spu.reg[f.ra()], b = spu.reg[f.rb()], t = spu.reg[f.rt()];
  return eachDouble(spu, f.rt(), [&](int i, exact::Rounding mode) {
    const std::uint32_t flags = operandFlags(a.dword(i)) | operandFlags(b.dword(i)) | operandFlags(t.dword(i));
    const Term x = termOf(a.dword(i)), y = termOf(b.dword(i)), z = termOf(t.dword(i));
    // (invalid also when RT is not a number: p.199 names infinity times zero without an exception)
    if (!isNan(a.dword(i)) && !isNan(b.dword(i)) && invalidProduct(x, y)) return withOperands(kInvalidResult, flags | kDoubleInvalid);
    DoubleResult r = addDouble(product(x, y), kMinus ? negated(z) : z, mode);
    if (kTurn && !isNan(r.bits)) r.bits ^= kDoubleSign;
    return withOperands(r, flags);
  });
}

template <bool kMinus>
inline Answer addDoubles(Spu& spu, std::uint32_t word) {
  const Fields f{word};
  const Quad a = spu.reg[f.ra()], b = spu.reg[f.rb()];
  return eachDouble(spu, f.rt(), [&](int i, exact::Rounding mode) {
    const Term y = termOf(b.dword(i));
    return withOperands(addDouble(termOf(a.dword(i)), kMinus ? negated(y) : y, mode), operandFlags(a.dword(i)) | operandFlags(b.dword(i)));
  });
}
}  // namespace detail
inline Answer op_dfa(Spu& spu, std::uint32_t word) { return detail::addDoubles<false>(spu, word); }
inline Answer op_dfs(Spu& spu, std::uint32_t word) { return detail::addDoubles<true>(spu, word); }
inline Answer op_dfm(Spu& spu, std::uint32_t word) {
  const Fields f{word};
  const Quad a = spu.reg[f.ra()], b = spu.reg[f.rb()];
  return detail::eachDouble(spu, f.rt(), [&](int i, exact::Rounding mode) {
    const detail::Term x = detail::termOf(a.dword(i)), y = detail::termOf(b.dword(i));
    return detail::withOperands(detail::invalidProduct(x, y) ? detail::kInvalidResult : detail::finishDouble(detail::product(x, y), mode),
                                detail::operandFlags(a.dword(i)) | detail::operandFlags(b.dword(i)));
  });
}
inline Answer op_dfma(Spu& spu, std::uint32_t word) { return detail::multiplyAdd<false, false>(spu, word); }
inline Answer op_dfms(Spu& spu, std::uint32_t word) { return detail::multiplyAdd<true, false>(spu, word); }
inline Answer op_dfnma(Spu& spu, std::uint32_t word) { return detail::multiplyAdd<false, true>(spu, word); }
inline Answer op_dfnms(Spu& spu, std::uint32_t word) { return detail::multiplyAdd<true, true>(spu, word); }

// Double to IEEE single, in the left word of each doubleword; the right word becomes zero (p.224). A denormal operand counts as zero
// here too, with DENORM in place of underflow (9.2.1).
inline Answer op_frds(Spu& spu, std::uint32_t word) {
  const Fields f{word};
  const Quad a = spu.reg[f.ra()];
  return detail::eachDouble(spu, f.rt(), [&](int i, exact::Rounding mode) -> detail::DoubleResult {
    const std::uint32_t flags = detail::operandFlags(a.dword(i));
    const std::uint64_t v = detail::withoutDenormal(a.dword(i));
    if (detail::isNan(v)) return {std::uint64_t{detail::kDefaultSingleNan} << 32, flags};
    if (detail::isInfinite(v) || detail::isZero(v)) {
      return {(v & detail::kDoubleSign) | (detail::isZero(v) ? 0 : exact::SingleFormat::kInfinity << 32), flags};
    }
    const exact::IeeeResult r = exact::roundTo<exact::SingleFormat>(detail::termOf(v).number, mode);
    return {r.bits << 32, detail::flagsOf(r)};
  });
}

// IEEE single in the left word of each doubleword to double, always exact (p.225). Not a number and denormal: as above.
inline Answer op_fesd(Spu& spu, std::uint32_t word) {
  const Fields f{word};
  const Quad a = spu.reg[f.ra()];
  return detail::eachDouble(spu, f.rt(), [&](int i, exact::Rounding) -> detail::DoubleResult {
    const std::uint32_t v = a.word[2 * i], size = v & 0x7fffffff;
    const std::uint64_t sign = std::uint64_t{v >> 31} << 63;
    if (size > 0x7f800000) return {detail::kDefaultNan, detail::kDoubleNan | ((v >> 22 & 1) == 0 ? detail::kDoubleInvalid : 0)};
    if (size < 0x00800000) return {sign, size != 0 ? detail::kDoubleDenormal : 0};
    if (size == 0x7f800000) return {sign | detail::kDoubleInfinity, 0};
    return {sign | ((std::uint64_t{size} << 29) + (std::uint64_t{1023 - 127} << 52)), 0};
  });
}

// ---- the optional instructions of version 1.2 (pp.226-230), off for the PS3 ----
namespace detail {
constexpr std::int64_t doubleSize(std::uint64_t v) { return static_cast<std::int64_t>(v & ~kDoubleSign); }
constexpr std::int64_t doubleOrder(std::uint64_t v) { return v >> 63 != 0 ? -doubleSize(v) : doubleSize(v); }

// A NaN makes the comparison false and is recorded as invalid. What becomes of a denormal operand isn't said for these; they are off for
// the PS3, so nothing had to be chosen.
template <class Compare>
inline Answer compareDoubles(Spu& spu, std::uint32_t word, Compare compare) {
  const Fields f{word};
  const Quad a = spu.reg[f.ra()], b = spu.reg[f.rb()];
  for (int i = 0; i < 2; ++i) {
    if (isDenormal(a.dword(i)) || isDenormal(b.dword(i))) return {Outcome::NotImplemented};
  }
  return eachDouble(spu, f.rt(), [&](int i, exact::Rounding) -> DoubleResult {
    if (isNan(a.dword(i)) || isNan(b.dword(i))) return {0, kDoubleInvalid};
    return {compare(a.dword(i), b.dword(i)) ? ~std::uint64_t{0} : 0, 0};
  });
}
inline Answer doubleEqual(Spu& spu, std::uint32_t word) {
  return compareDoubles(spu, word, [](std::uint64_t a, std::uint64_t b) { return doubleOrder(a) == doubleOrder(b); });
}
inline Answer doubleSizeEqual(Spu& spu, std::uint32_t word) {
  return compareDoubles(spu, word, [](std::uint64_t a, std::uint64_t b) { return doubleSize(a) == doubleSize(b); });
}
inline Answer doubleGreater(Spu& spu, std::uint32_t word) {
  return compareDoubles(spu, word, [](std::uint64_t a, std::uint64_t b) { return doubleOrder(a) > doubleOrder(b); });
}
inline Answer doubleSizeGreater(Spu& spu, std::uint32_t word) {
  return compareDoubles(spu, word, [](std::uint64_t a, std::uint64_t b) { return doubleSize(a) > doubleSize(b); });
}
// The immediate's seven bits, from the left: NaN, +infinity, -infinity, +0, -0, positive denormal, negative denormal.
inline Answer doubleIsSpecial(Spu& spu, std::uint32_t word) {
  const Fields f{word};
  const Quad a = spu.reg[f.ra()];
  return eachDouble(spu, f.rt(), [&](int i, exact::Rounding) -> DoubleResult {
    const std::uint64_t v = a.dword(i);
    const unsigned negative = v >> 63 != 0;
    const unsigned kind = isNan(v)        ? 0x40u
                          : isInfinite(v) ? 0x20u >> negative
                          : isZero(v)     ? 0x08u >> negative
                          : isDenormal(v) ? 0x02u >> negative
                                          : 0u;
    return {(kind & f.i7()) != 0 ? ~std::uint64_t{0} : 0, 0};
  });
}
template <Operation kOperation>
inline Answer optional(Spu& spu, std::uint32_t word) {
  if constexpr (kHasDoubleCompare) return kOperation(spu, word);
  return {Outcome::NotAnInstruction};
}
}  // namespace detail
inline Answer op_dfceq(Spu& spu, std::uint32_t word) { return detail::optional<detail::doubleEqual>(spu, word); }
inline Answer op_dfcmeq(Spu& spu, std::uint32_t word) { return detail::optional<detail::doubleSizeEqual>(spu, word); }
inline Answer op_dfcgt(Spu& spu, std::uint32_t word) { return detail::optional<detail::doubleGreater>(spu, word); }
inline Answer op_dfcmgt(Spu& spu, std::uint32_t word) { return detail::optional<detail::doubleSizeGreater>(spu, word); }
inline Answer op_dftsv(Spu& spu, std::uint32_t word) { return detail::optional<detail::doubleIsSpecial>(spu, word); }

}  // namespace ps3::spu
