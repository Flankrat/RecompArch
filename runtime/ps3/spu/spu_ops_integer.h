// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: the PS3's SPU, chapters 5 to 7 without the branches: whole numbers, logic, shifts and rotates, compares.
#pragma once

#include <bit>

#include "spu_state.h"

namespace ps3::spu {

// Shapes. In the expression a, b, c and t are the values of RA, RB, RC and RT before the instruction, i is the slot's number,
// and imm is the immediate. All sources are copied first, so the target may be any of them.
#define PS3_SPU_RR(name, each, expression)                                                \
  PS3_SPU_OPERATION op_##name(Spu& spu, std::uint32_t word) {                             \
    const Fields f{word};                                                                 \
    const Quad a = spu.reg[f.ra()], b = spu.reg[f.rb()];                                  \
    spu.reg[f.rt()] = each([&](int i) -> std::uint32_t { return (expression); });         \
    return {};                                                                            \
  }
#define PS3_SPU_R(name, each, expression)                                                 \
  PS3_SPU_OPERATION op_##name(Spu& spu, std::uint32_t word) {                             \
    const Fields f{word};                                                                 \
    const Quad a = spu.reg[f.ra()];                                                       \
    spu.reg[f.rt()] = each([&](int i) -> std::uint32_t { return (expression); });         \
    return {};                                                                            \
  }
#define PS3_SPU_RRT(name, each, expression)                                               \
  PS3_SPU_OPERATION op_##name(Spu& spu, std::uint32_t word) {                             \
    const Fields f{word};                                                                 \
    const Quad a = spu.reg[f.ra()], b = spu.reg[f.rb()], t = spu.reg[f.rt()];             \
    spu.reg[f.rt()] = each([&](int i) -> std::uint32_t { return (expression); });         \
    return {};                                                                            \
  }
#define PS3_SPU_RRR(name, each, expression)                                               \
  PS3_SPU_OPERATION op_##name(Spu& spu, std::uint32_t word) {                             \
    const Fields f{word};                                                                 \
    const Quad a = spu.reg[f.ra()], b = spu.reg[f.rb()], c = spu.reg[f.rc()];             \
    spu.reg[f.rt4()] = each([&](int i) -> std::uint32_t { return (expression); });        \
    return {};                                                                            \
  }
#define PS3_SPU_RI(name, each, immediate, expression)                                     \
  PS3_SPU_OPERATION op_##name(Spu& spu, std::uint32_t word) {                             \
    const Fields f{word};                                                                 \
    const Quad a = spu.reg[f.ra()];                                                       \
    const std::uint32_t imm = f.immediate();                                              \
    spu.reg[f.rt()] = each([&](int i) -> std::uint32_t { return (expression); });         \
    return {};                                                                            \
  }

// Add and subtract. "Subtract from" is RB - RA.
PS3_SPU_RR(ah, eachHalf, a.half(i) + b.half(i))
PS3_SPU_RI(ahi, eachHalf, i10, a.half(i) + imm)
PS3_SPU_RR(a, eachWord, a.word[i] + b.word[i])
PS3_SPU_RI(ai, eachWord, i10, a.word[i] + imm)
PS3_SPU_RR(sfh, eachHalf, b.half(i) - a.half(i))
PS3_SPU_RI(sfhi, eachHalf, i10, imm - a.half(i))
PS3_SPU_RR(sf, eachWord, b.word[i] - a.word[i])
PS3_SPU_RI(sfi, eachWord, i10, imm - a.word[i])

// With carry: the last bit of each word of RT is the carry in. For subtraction 1 means "no borrow".
namespace detail {
constexpr std::uint32_t carryOut(std::uint32_t x, std::uint32_t y, std::uint32_t carry) {
  return static_cast<std::uint32_t>((std::uint64_t{x} + y + carry) >> 32);
}
}  // namespace detail
PS3_SPU_RRT(addx, eachWord, a.word[i] + b.word[i] + (t.word[i] & 1))
PS3_SPU_RR(cg, eachWord, detail::carryOut(a.word[i], b.word[i], 0))
PS3_SPU_RRT(cgx, eachWord, detail::carryOut(a.word[i], b.word[i], t.word[i] & 1))
PS3_SPU_RRT(sfx, eachWord, b.word[i] + ~a.word[i] + (t.word[i] & 1))
PS3_SPU_RR(bg, eachWord, detail::carryOut(b.word[i], ~a.word[i], 1))
PS3_SPU_RRT(bgx, eachWord, detail::carryOut(b.word[i], ~a.word[i], t.word[i] & 1))

// Multiply, 16 by 16 bits. The products are formed as unsigned words; signed factors are extended first, which gives the same 32 bits.
namespace detail {
constexpr std::uint32_t lowSigned(std::uint32_t v) { return static_cast<std::uint32_t>(signedHalf(v)); }
constexpr std::uint32_t highSigned(std::uint32_t v) { return static_cast<std::uint32_t>(signedWord(v) >> 16); }
}  // namespace detail
PS3_SPU_RR(mpy, eachWord, detail::lowSigned(a.word[i]) * detail::lowSigned(b.word[i]))
PS3_SPU_RR(mpyu, eachWord, (a.word[i] & 0xffff) * (b.word[i] & 0xffff))
PS3_SPU_RI(mpyi, eachWord, i10, detail::lowSigned(a.word[i]) * imm)
PS3_SPU_RI(mpyui, eachWord, i10, (a.word[i] & 0xffff) * (imm & 0xffff))
PS3_SPU_RRR(mpya, eachWord, detail::lowSigned(a.word[i]) * detail::lowSigned(b.word[i]) + c.word[i])
PS3_SPU_RR(mpyh, eachWord, (a.word[i] >> 16) * (b.word[i] & 0xffff) << 16)
PS3_SPU_RR(mpys, eachWord, detail::highSigned(detail::lowSigned(a.word[i]) * detail::lowSigned(b.word[i])))
PS3_SPU_RR(mpyhh, eachWord, detail::highSigned(a.word[i]) * detail::highSigned(b.word[i]))
PS3_SPU_RRT(mpyhha, eachWord, detail::highSigned(a.word[i]) * detail::highSigned(b.word[i]) + t.word[i])
PS3_SPU_RR(mpyhhu, eachWord, (a.word[i] >> 16) * (b.word[i] >> 16))
PS3_SPU_RRT(mpyhhau, eachWord, (a.word[i] >> 16) * (b.word[i] >> 16) + t.word[i])

// Counting, averages, sums, sign extension.
PS3_SPU_R(clz, eachWord, static_cast<std::uint32_t>(std::countl_zero(a.word[i])))
PS3_SPU_R(cntb, eachByte, static_cast<std::uint32_t>(std::popcount(a.byte(i))))
PS3_SPU_RR(avgb, eachByte, (a.byte(i) + b.byte(i) + 1) >> 1)
PS3_SPU_RR(absdb, eachByte, a.byte(i) > b.byte(i) ? a.byte(i) - b.byte(i) : b.byte(i) - a.byte(i))
namespace detail {
constexpr std::uint32_t byteSum(const Quad& q, int i) {
  return q.byte(4 * i) + q.byte(4 * i + 1) + q.byte(4 * i + 2) + q.byte(4 * i + 3);
}
}  // namespace detail
PS3_SPU_RR(sumb, eachWord, detail::byteSum(b, i) << 16 | detail::byteSum(a, i))
PS3_SPU_R(xsbh, eachHalf, static_cast<std::uint32_t>(signedByte(a.byte(2 * i + 1))))
PS3_SPU_R(xshw, eachWord, detail::lowSigned(a.word[i]))
PS3_SPU_R(xswd, eachWord, (i & 1) != 0 ? a.word[i] : static_cast<std::uint32_t>(signedWord(a.word[i + 1]) >> 31))

// Masks from bits, and bits from slots; both use the right end of the preferred slot.
PS3_SPU_R(fsmb, eachByte, maskIf((a.word[0] >> (15 - i) & 1) != 0))
PS3_SPU_R(fsmh, eachHalf, maskIf((a.word[0] >> (7 - i) & 1) != 0))
PS3_SPU_R(fsm, eachWord, maskIf((a.word[0] >> (3 - i) & 1) != 0))
namespace detail {
template <class Slot>
constexpr Quad gatherBits(int slots, Slot slot) {
  std::uint32_t bits = 0;
  for (int i = 0; i < slots; ++i) bits = bits << 1 | (slot(i) & 1);
  return quadFromPreferred(bits);
}
}  // namespace detail
PS3_SPU_OPERATION op_gbb(Spu& spu, std::uint32_t word) {
  const Fields f{word};
  const Quad a = spu.reg[f.ra()];
  spu.reg[f.rt()] = detail::gatherBits(16, [&](int i) { return a.byte(i); });
  return {};
}
PS3_SPU_OPERATION op_gbh(Spu& spu, std::uint32_t word) {
  const Fields f{word};
  const Quad a = spu.reg[f.ra()];
  spu.reg[f.rt()] = detail::gatherBits(8, [&](int i) { return a.half(i); });
  return {};
}
PS3_SPU_OPERATION op_gb(Spu& spu, std::uint32_t word) {
  const Fields f{word};
  const Quad a = spu.reg[f.ra()];
  spu.reg[f.rt()] = detail::gatherBits(4, [&](int i) { return a.word[i]; });
  return {};
}

// Logic.
PS3_SPU_RR(and, eachWord, a.word[i] & b.word[i])
PS3_SPU_RR(andc, eachWord, a.word[i] & ~b.word[i])
PS3_SPU_RI(andbi, eachByte, i10, a.byte(i) & imm)
PS3_SPU_RI(andhi, eachHalf, i10, a.half(i) & imm)
PS3_SPU_RI(andi, eachWord, i10, a.word[i] & imm)
PS3_SPU_RR(or, eachWord, a.word[i] | b.word[i])
PS3_SPU_RR(orc, eachWord, a.word[i] | ~b.word[i])
PS3_SPU_RI(orbi, eachByte, i10, a.byte(i) | imm)
PS3_SPU_RI(orhi, eachHalf, i10, a.half(i) | imm)
PS3_SPU_RI(ori, eachWord, i10, a.word[i] | imm)
PS3_SPU_R(orx, eachWord, i == 0 ? a.word[0] | a.word[1] | a.word[2] | a.word[3] : 0)
PS3_SPU_RR(xor, eachWord, a.word[i] ^ b.word[i])
PS3_SPU_RI(xorbi, eachByte, i10, a.byte(i) ^ imm)
PS3_SPU_RI(xorhi, eachHalf, i10, a.half(i) ^ imm)
PS3_SPU_RI(xori, eachWord, i10, a.word[i] ^ imm)
PS3_SPU_RR(nand, eachWord, ~(a.word[i] & b.word[i]))
PS3_SPU_RR(nor, eachWord, ~(a.word[i] | b.word[i]))
PS3_SPU_RR(eqv, eachWord, ~(a.word[i] ^ b.word[i]))
PS3_SPU_RRR(selb, eachWord, (c.word[i] & b.word[i]) | (~c.word[i] & a.word[i]))

// Each byte of RC picks a byte of RA followed by RB, or one of three constants (table 5-1, p.116).
namespace detail {
constexpr std::uint32_t pickByte(const Quad& a, const Quad& b, std::uint32_t control) {
  if ((control & 0xc0) == 0x80) return 0x00;
  if ((control & 0xe0) == 0xc0) return 0xff;
  if ((control & 0xe0) == 0xe0) return 0x80;
  return ((control & 0x10) != 0 ? b : a).byte(static_cast<int>(control & 15));
}
}  // namespace detail
PS3_SPU_RRR(shufb, eachByte, detail::pickByte(a, b, c.byte(i)))

// Shifts and rotates of halfwords and words. Right shifts are written "rotate and mask": the count is the negative of what is given.
// One bit more of the count is used than the slot needs, so a slot can be shifted out completely.
namespace detail {
constexpr std::uint32_t leftHalf(std::uint32_t v, std::uint32_t n) { return v << (n & 31); }  // a halfword leaves the kept 16 bits
constexpr std::uint32_t leftWord(std::uint32_t v, std::uint32_t n) { return (n & 63) < 32 ? v << (n & 63) : 0; }
constexpr std::uint32_t turnHalf(std::uint32_t v, std::uint32_t n) { return v << (n & 15) | v >> (16 - (n & 15)); }
constexpr std::uint32_t turnWord(std::uint32_t v, std::uint32_t n) { return std::rotl(v, static_cast<int>(n & 31)); }
constexpr std::uint32_t rightHalf(std::uint32_t v, std::uint32_t n) { return v >> ((0 - n) & 31); }
constexpr std::uint32_t rightWord(std::uint32_t v, std::uint32_t n) { return ((0 - n) & 63) < 32 ? v >> ((0 - n) & 63) : 0; }
constexpr std::uint32_t rightHalfSigned(std::uint32_t v, std::uint32_t n) {
  return static_cast<std::uint32_t>(signedHalf(v) >> ((0 - n) & 31));
}
constexpr std::uint32_t rightWordSigned(std::uint32_t v, std::uint32_t n) {
  const std::uint32_t count = (0 - n) & 63;
  return static_cast<std::uint32_t>(signedWord(v) >> (count < 32 ? count : 31));
}
}  // namespace detail
PS3_SPU_RR(shlh, eachHalf, detail::leftHalf(a.half(i), b.half(i)))
PS3_SPU_RI(shlhi, eachHalf, i7, detail::leftHalf(a.half(i), imm))
PS3_SPU_RR(shl, eachWord, detail::leftWord(a.word[i], b.word[i]))
PS3_SPU_RI(shli, eachWord, i7, detail::leftWord(a.word[i], imm))
PS3_SPU_RR(roth, eachHalf, detail::turnHalf(a.half(i), b.half(i)))
PS3_SPU_RI(rothi, eachHalf, i7, detail::turnHalf(a.half(i), imm))
PS3_SPU_RR(rot, eachWord, detail::turnWord(a.word[i], b.word[i]))
PS3_SPU_RI(roti, eachWord, i7, detail::turnWord(a.word[i], imm))
PS3_SPU_RR(rothm, eachHalf, detail::rightHalf(a.half(i), b.half(i)))
PS3_SPU_RI(rothmi, eachHalf, i7, detail::rightHalf(a.half(i), imm))
PS3_SPU_RR(rotm, eachWord, detail::rightWord(a.word[i], b.word[i]))
PS3_SPU_RI(rotmi, eachWord, i7, detail::rightWord(a.word[i], imm))
PS3_SPU_RR(rotmah, eachHalf, detail::rightHalfSigned(a.half(i), b.half(i)))
PS3_SPU_RI(rotmahi, eachHalf, i7, detail::rightHalfSigned(a.half(i), imm))
PS3_SPU_RR(rotma, eachWord, detail::rightWordSigned(a.word[i], b.word[i]))
PS3_SPU_RI(rotmai, eachWord, i7, detail::rightWordSigned(a.word[i], imm))

// Shifts and rotates of the whole register. The count comes from RB's preferred slot or the immediate: bits (its last three), bytes (its
// last five), or bytes from a count in bits (the five above the last three).
namespace detail {
constexpr Quad leftBytes(const Quad& q, std::uint32_t n) { return (n & 31) < 16 ? shiftLeft(q, 8 * (n & 31)) : Quad{}; }
constexpr Quad rightBytes(const Quad& q, std::uint32_t n) { return ((0 - n) & 31) < 16 ? shiftRight(q, 8 * ((0 - n) & 31)) : Quad{}; }
constexpr Quad turnBytes(const Quad& q, std::uint32_t n) { return rotateLeft(q, 8 * (n & 15)); }
constexpr Quad leftBits(const Quad& q, std::uint32_t n) { return shiftLeft(q, n & 7); }
constexpr Quad rightBits(const Quad& q, std::uint32_t n) { return shiftRight(q, (0 - n) & 7); }
constexpr Quad turnBits(const Quad& q, std::uint32_t n) { return rotateLeft(q, n & 7); }
}  // namespace detail
#define PS3_SPU_WHOLE(name, move, count)                              \
  PS3_SPU_OPERATION op_##name(Spu& spu, std::uint32_t word) {         \
    const Fields f{word};                                             \
    spu.reg[f.rt()] = detail::move(spu.reg[f.ra()], count);           \
    return {};                                                        \
  }
PS3_SPU_WHOLE(shlqbi, leftBits, spu.reg[f.rb()].word[0])
PS3_SPU_WHOLE(shlqbii, leftBits, f.i7())
PS3_SPU_WHOLE(shlqby, leftBytes, spu.reg[f.rb()].word[0])
PS3_SPU_WHOLE(shlqbyi, leftBytes, f.i7())
PS3_SPU_WHOLE(shlqbybi, leftBytes, spu.reg[f.rb()].word[0] >> 3)
PS3_SPU_WHOLE(rotqby, turnBytes, spu.reg[f.rb()].word[0])
PS3_SPU_WHOLE(rotqbyi, turnBytes, f.i7())
PS3_SPU_WHOLE(rotqbybi, turnBytes, spu.reg[f.rb()].word[0] >> 3)
PS3_SPU_WHOLE(rotqbi, turnBits, spu.reg[f.rb()].word[0])
PS3_SPU_WHOLE(rotqbii, turnBits, f.i7())
PS3_SPU_WHOLE(rotqmby, rightBytes, spu.reg[f.rb()].word[0])
PS3_SPU_WHOLE(rotqmbyi, rightBytes, f.i7())
PS3_SPU_WHOLE(rotqmbybi, rightBytes, spu.reg[f.rb()].word[0] >> 3)
PS3_SPU_WHOLE(rotqmbi, rightBits, spu.reg[f.rb()].word[0])
PS3_SPU_WHOLE(rotqmbii, rightBits, f.i7())
#undef PS3_SPU_WHOLE

// Compares: a slot of ones where true.
PS3_SPU_RR(ceqb, eachByte, maskIf(a.byte(i) == b.byte(i)))
PS3_SPU_RI(ceqbi, eachByte, i10, maskIf(a.byte(i) == (imm & 0xff)))
PS3_SPU_RR(ceqh, eachHalf, maskIf(a.half(i) == b.half(i)))
PS3_SPU_RI(ceqhi, eachHalf, i10, maskIf(a.half(i) == (imm & 0xffff)))
PS3_SPU_RR(ceq, eachWord, maskIf(a.word[i] == b.word[i]))
PS3_SPU_RI(ceqi, eachWord, i10, maskIf(a.word[i] == imm))
PS3_SPU_RR(cgtb, eachByte, maskIf(signedByte(a.byte(i)) > signedByte(b.byte(i))))
PS3_SPU_RI(cgtbi, eachByte, i10, maskIf(signedByte(a.byte(i)) > signedByte(imm)))
PS3_SPU_RR(cgth, eachHalf, maskIf(signedHalf(a.half(i)) > signedHalf(b.half(i))))
PS3_SPU_RI(cgthi, eachHalf, i10, maskIf(signedHalf(a.half(i)) > signedWord(imm)))
PS3_SPU_RR(cgt, eachWord, maskIf(signedWord(a.word[i]) > signedWord(b.word[i])))
PS3_SPU_RI(cgti, eachWord, i10, maskIf(signedWord(a.word[i]) > signedWord(imm)))
PS3_SPU_RR(clgtb, eachByte, maskIf(a.byte(i) > b.byte(i)))
PS3_SPU_RI(clgtbi, eachByte, i10, maskIf(a.byte(i) > (imm & 0xff)))
PS3_SPU_RR(clgth, eachHalf, maskIf(a.half(i) > b.half(i)))
PS3_SPU_RI(clgthi, eachHalf, i10, maskIf(a.half(i) > (imm & 0xffff)))
PS3_SPU_RR(clgt, eachWord, maskIf(a.word[i] > b.word[i]))
PS3_SPU_RI(clgti, eachWord, i10, maskIf(a.word[i] > imm))

#undef PS3_SPU_RR
#undef PS3_SPU_R
#undef PS3_SPU_RRT
#undef PS3_SPU_RRR
#undef PS3_SPU_RI

}  // namespace ps3::spu
