// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: the PS3's SPU: branches and halts (chapter 7), hints (8), stop and synchronise (10), channels (11), interrupts (12).
#pragma once

#include <atomic>

#include "spu_state.h"

namespace ps3::spu {

namespace detail {
inline Answer goTo(Spu& spu, std::uint32_t address) {
  spu.pc = address & kCodeAddressMask;
  return {};
}
inline Answer goOn(Spu& spu) { return goTo(spu, spu.pc + 4); }

inline Quad linkValue(const Spu& spu) { return quadFromPreferred((spu.pc + 4) & kAddressLimit); }

// Branches through a register can also switch interrupts: bit 12 (D) off, bit 13 (E) on, neither: unchanged. Both is
// reserved, but only for a branch that is taken; one that isn't taken doesn't look at them and goes on (pp.180, 186 to 189).
constexpr bool reservedSwitch(std::uint32_t word) { return (word >> 18 & 3) == 3; }
inline void switchInterrupts(Spu& spu, std::uint32_t word) {
  if ((word >> 19 & 1) != 0) spu.interruptsOn = false;
  if ((word >> 18 & 1) != 0) spu.interruptsOn = true;
}
inline Answer indirect(Spu& spu, std::uint32_t word, bool taken) {
  if (!taken) return goOn(spu);
  if (reservedSwitch(word)) return {Outcome::NotImplemented};
  switchInterrupts(spu, word);
  return goTo(spu, spu.reg[Fields{word}.ra()].word[0]);
}

inline Answer relative(Spu& spu, std::uint32_t word, bool taken) {
  return taken ? goTo(spu, spu.pc + Fields{word}.codeOffset()) : goOn(spu);
}

inline Answer haltIf(Spu& spu, bool condition) {
  goOn(spu);
  return {condition ? Outcome::Halted : Outcome::Done};
}
}  // namespace detail

PS3_SPU_OPERATION op_br(Spu& spu, std::uint32_t word) { return detail::relative(spu, word, true); }
PS3_SPU_OPERATION op_bra(Spu& spu, std::uint32_t word) { return detail::goTo(spu, Fields{word}.codeOffset()); }
PS3_SPU_OPERATION op_brsl(Spu& spu, std::uint32_t word) {
  spu.reg[Fields{word}.rt()] = detail::linkValue(spu);
  return detail::relative(spu, word, true);
}
PS3_SPU_OPERATION op_brasl(Spu& spu, std::uint32_t word) {
  spu.reg[Fields{word}.rt()] = detail::linkValue(spu);
  return detail::goTo(spu, Fields{word}.codeOffset());
}

PS3_SPU_OPERATION op_brnz(Spu& spu, std::uint32_t word) {
  return detail::relative(spu, word, spu.reg[Fields{word}.rt()].word[0] != 0);
}
PS3_SPU_OPERATION op_brz(Spu& spu, std::uint32_t word) {
  return detail::relative(spu, word, spu.reg[Fields{word}.rt()].word[0] == 0);
}
PS3_SPU_OPERATION op_brhnz(Spu& spu, std::uint32_t word) {
  return detail::relative(spu, word, spu.reg[Fields{word}.rt()].half(1) != 0);
}
PS3_SPU_OPERATION op_brhz(Spu& spu, std::uint32_t word) {
  return detail::relative(spu, word, spu.reg[Fields{word}.rt()].half(1) == 0);
}

PS3_SPU_OPERATION op_bi(Spu& spu, std::uint32_t word) { return detail::indirect(spu, word, true); }
PS3_SPU_OPERATION op_biz(Spu& spu, std::uint32_t word) {
  return detail::indirect(spu, word, spu.reg[Fields{word}.rt()].word[0] == 0);
}
PS3_SPU_OPERATION op_binz(Spu& spu, std::uint32_t word) {
  return detail::indirect(spu, word, spu.reg[Fields{word}.rt()].word[0] != 0);
}
PS3_SPU_OPERATION op_bihz(Spu& spu, std::uint32_t word) {
  return detail::indirect(spu, word, spu.reg[Fields{word}.rt()].half(1) == 0);
}
PS3_SPU_OPERATION op_bihnz(Spu& spu, std::uint32_t word) {
  return detail::indirect(spu, word, spu.reg[Fields{word}.rt()].half(1) != 0);
}

// The target is read before the link is written, so both may be the same register (pp.180, 181).
PS3_SPU_OPERATION op_bisl(Spu& spu, std::uint32_t word) {
  const Quad link = detail::linkValue(spu);
  const Answer answer = detail::indirect(spu, word, true);
  if (answer.outcome == Outcome::Done) spu.reg[Fields{word}.rt()] = link;
  return answer;
}
// Branch if an event waits; the link is written either way.
PS3_SPU_OPERATION op_bisled(Spu& spu, std::uint32_t word) {
  const Quad link = detail::linkValue(spu);
  const Answer answer = detail::indirect(spu, word, spu.door->eventWaiting(spu));
  if (answer.outcome == Outcome::Done) spu.reg[Fields{word}.rt()] = link;
  return answer;
}
PS3_SPU_OPERATION op_iret(Spu& spu, std::uint32_t word) {
  if (detail::reservedSwitch(word)) return {Outcome::NotImplemented};
  detail::switchInterrupts(spu, word);
  return detail::goTo(spu, spu.interruptReturn);
}

PS3_SPU_OPERATION op_heq(Spu& spu, std::uint32_t word) {
  const Fields f{word};
  return detail::haltIf(spu, spu.reg[f.ra()].word[0] == spu.reg[f.rb()].word[0]);
}
PS3_SPU_OPERATION op_heqi(Spu& spu, std::uint32_t word) {
  const Fields f{word};
  return detail::haltIf(spu, spu.reg[f.ra()].word[0] == f.i10());
}
PS3_SPU_OPERATION op_hgt(Spu& spu, std::uint32_t word) {
  const Fields f{word};
  return detail::haltIf(spu, signedWord(spu.reg[f.ra()].word[0]) > signedWord(spu.reg[f.rb()].word[0]));
}
PS3_SPU_OPERATION op_hgti(Spu& spu, std::uint32_t word) {
  const Fields f{word};
  return detail::haltIf(spu, signedWord(spu.reg[f.ra()].word[0]) > signedWord(f.i10()));
}
PS3_SPU_OPERATION op_hlgt(Spu& spu, std::uint32_t word) {
  const Fields f{word};
  return detail::haltIf(spu, spu.reg[f.ra()].word[0] > spu.reg[f.rb()].word[0]);
}
PS3_SPU_OPERATION op_hlgti(Spu& spu, std::uint32_t word) {
  const Fields f{word};
  return detail::haltIf(spu, spu.reg[f.ra()].word[0] > f.i10());
}

// Hints and no-operations change nothing.
PS3_SPU_OPERATION op_hbr(Spu&, std::uint32_t) { return {}; }
PS3_SPU_OPERATION op_hbra(Spu&, std::uint32_t) { return {}; }
PS3_SPU_OPERATION op_hbrr(Spu&, std::uint32_t) { return {}; }
PS3_SPU_OPERATION op_lnop(Spu&, std::uint32_t) { return {}; }
PS3_SPU_OPERATION op_nop(Spu&, std::uint32_t) { return {}; }

PS3_SPU_OPERATION op_stop(Spu& spu, std::uint32_t word) {
  detail::goOn(spu);
  return {Outcome::Stopped, static_cast<std::uint16_t>(word & 0x3fff)};
}
// It stops like stop, but the document doesn't say with which code (p.239). Its three register fields lie where stop has its code, so
// taking them for one could look like a request the program never made: kNoStopCode says that there is none.
PS3_SPU_OPERATION op_stopd(Spu& spu, std::uint32_t) {
  detail::goOn(spu);
  return {Outcome::Stopped, kNoStopCode};
}

// Everything before is finished and visible to other threads before anything after. This interpreter has no copy of the code and no
// pending channel work, so sync's two further effects need nothing here.
PS3_SPU_OPERATION op_sync(Spu&, std::uint32_t) {
  std::atomic_thread_fence(std::memory_order_seq_cst);
  return {};
}
PS3_SPU_OPERATION op_dsync(Spu&, std::uint32_t) {
  std::atomic_thread_fence(std::memory_order_seq_cst);
  return {};
}

// Special registers. The document names none, so none is defined here; for such a one reading gives zeros and writing does nothing
// (pp.244, 245).
PS3_SPU_OPERATION op_mfspr(Spu& spu, std::uint32_t word) {
  spu.reg[Fields{word}.rt()] = Quad{};
  return {};
}
PS3_SPU_OPERATION op_mtspr(Spu&, std::uint32_t) { return {}; }

namespace detail {
constexpr Answer channelAnswer(ChannelReply reply) {
  switch (reply) {
    case ChannelReply::Taken: return {};
    case ChannelReply::NotNow: return {Outcome::WaitingForChannel};
    case ChannelReply::NoSuchChannel: break;
  }
  return {Outcome::NotImplemented};
}
}  // namespace detail
PS3_SPU_OPERATION op_rdch(Spu& spu, std::uint32_t word) {
  const Fields f{word};
  Quad value{};
  const ChannelReply reply = spu.door->readChannel(spu, f.ra(), value);
  if (reply == ChannelReply::Taken) spu.reg[f.rt()] = value;
  return detail::channelAnswer(reply);
}
PS3_SPU_OPERATION op_wrch(Spu& spu, std::uint32_t word) {
  const Fields f{word};
  const Quad value = spu.reg[f.rt()];
  return detail::channelAnswer(spu.door->writeChannel(spu, f.ra(), value));
}
PS3_SPU_OPERATION op_rchcnt(Spu& spu, std::uint32_t word) {
  const Fields f{word};
  spu.reg[f.rt()] = quadFromPreferred(spu.door->channelCount(spu, f.ra()));
  return {};
}

}  // namespace ps3::spu
