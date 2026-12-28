// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: the PS3's SPU, chapters 3 and 4: loads, stores, shuffle patterns for single values, constants.
#pragma once

#include "spu_state.h"

namespace ps3::spu {

namespace detail {
inline Answer loadTo(Spu& spu, unsigned target, std::uint32_t address) {
  spu.reg[target] = loadQuad(spu, address);
  return {};
}

inline Answer storeFrom(Spu& spu, unsigned source, std::uint32_t address) {
  storeQuad(spu, address, spu.reg[source]);
  return {};
}

// The control word for shufb that puts a value of `size` bytes from the first register's preferred slot (a doubleword: its left half) at
// `address` and keeps all other bytes of the second register (appendix B): bytes 10..1f, with the value's own byte numbers at its place.
constexpr Quad insertPattern(std::uint32_t address, unsigned size) {
  const unsigned place = address & 15 & ~(size - 1);
  const unsigned first = size < 4 ? 4 - size : 0;
  return eachByte([&](int i) {
    const unsigned at = static_cast<unsigned>(i);
    return at - place < size ? first + (at - place) : 0x10 + at;
  });
}
}  // namespace detail

// Address: preferred slot of RA plus the signed immediate, in quadwords.
PS3_SPU_OPERATION op_lqd(Spu& spu, std::uint32_t word) {
  const Fields f{word};
  return detail::loadTo(spu, f.rt(), spu.reg[f.ra()].word[0] + (f.i10() << 4));
}
PS3_SPU_OPERATION op_lqx(Spu& spu, std::uint32_t word) {
  const Fields f{word};
  return detail::loadTo(spu, f.rt(), spu.reg[f.ra()].word[0] + spu.reg[f.rb()].word[0]);
}
PS3_SPU_OPERATION op_lqa(Spu& spu, std::uint32_t word) {
  const Fields f{word};
  return detail::loadTo(spu, f.rt(), f.codeOffset());
}
PS3_SPU_OPERATION op_lqr(Spu& spu, std::uint32_t word) {
  const Fields f{word};
  return detail::loadTo(spu, f.rt(), spu.pc + f.codeOffset());
}
PS3_SPU_OPERATION op_stqd(Spu& spu, std::uint32_t word) {
  const Fields f{word};
  return detail::storeFrom(spu, f.rt(), spu.reg[f.ra()].word[0] + (f.i10() << 4));
}
PS3_SPU_OPERATION op_stqx(Spu& spu, std::uint32_t word) {
  const Fields f{word};
  return detail::storeFrom(spu, f.rt(), spu.reg[f.ra()].word[0] + spu.reg[f.rb()].word[0]);
}
PS3_SPU_OPERATION op_stqa(Spu& spu, std::uint32_t word) {
  const Fields f{word};
  return detail::storeFrom(spu, f.rt(), f.codeOffset());
}
PS3_SPU_OPERATION op_stqr(Spu& spu, std::uint32_t word) {
  const Fields f{word};
  return detail::storeFrom(spu, f.rt(), spu.pc + f.codeOffset());
}

// Generate controls: the d forms add a signed 7-bit immediate (in bytes), the x forms RB.
#define PS3_SPU_INSERT_PATTERN(name, size)                                                     \
  PS3_SPU_OPERATION op_##name##d(Spu& spu, std::uint32_t word) {                               \
    const Fields f{word};                                                                      \
    spu.reg[f.rt()] = detail::insertPattern(spu.reg[f.ra()].word[0] + f.i7(), size);           \
    return {};                                                                                 \
  }                                                                                            \
  PS3_SPU_OPERATION op_##name##x(Spu& spu, std::uint32_t word) {                               \
    const Fields f{word};                                                                      \
    spu.reg[f.rt()] = detail::insertPattern(spu.reg[f.ra()].word[0] + spu.reg[f.rb()].word[0], size); \
    return {};                                                                                 \
  }
PS3_SPU_INSERT_PATTERN(cb, 1)
PS3_SPU_INSERT_PATTERN(ch, 2)
PS3_SPU_INSERT_PATTERN(cw, 4)
PS3_SPU_INSERT_PATTERN(cd, 8)
#undef PS3_SPU_INSERT_PATTERN

PS3_SPU_OPERATION op_ilh(Spu& spu, std::uint32_t word) {
  const Fields f{word};
  spu.reg[f.rt()] = eachHalf([&](int) { return f.i16(); });
  return {};
}
PS3_SPU_OPERATION op_ilhu(Spu& spu, std::uint32_t word) {
  const Fields f{word};
  spu.reg[f.rt()] = eachWord([&](int) { return f.i16() << 16; });
  return {};
}
PS3_SPU_OPERATION op_il(Spu& spu, std::uint32_t word) {
  const Fields f{word};
  spu.reg[f.rt()] = eachWord([&](int) { return f.i16Extended(); });
  return {};
}
PS3_SPU_OPERATION op_ila(Spu& spu, std::uint32_t word) {
  const Fields f{word};
  spu.reg[f.rt()] = eachWord([&](int) { return f.i18(); });
  return {};
}
PS3_SPU_OPERATION op_iohl(Spu& spu, std::uint32_t word) {
  const Fields f{word};
  const Quad t = spu.reg[f.rt()];
  spu.reg[f.rt()] = eachWord([&](int i) { return t.word[i] | f.i16(); });
  return {};
}
PS3_SPU_OPERATION op_fsmbi(Spu& spu, std::uint32_t word) {
  const Fields f{word};
  spu.reg[f.rt()] = eachByte([&](int i) { return maskIf((f.i16() >> (15 - i) & 1) != 0); });
  return {};
}

}  // namespace ps3::spu
