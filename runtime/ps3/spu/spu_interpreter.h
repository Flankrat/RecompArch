// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: the PS3's SPU: every instruction's function, and running them one after the other.
//
// A translator calls the functions directly with the instruction word as a constant, for example op_ai(spu, 0x1c004083). All of an
// instruction's fields are then known while compiling, so only the work itself remains. Which functions need Spu::pc, and which leave
// the next address in it, says the list (spu_instructions.def).
#pragma once

#include <array>
#include <cstdint>

#include "spu_ops_control.h"
#include "spu_ops_float.h"
#include "spu_ops_integer.h"
#include "spu_ops_memory.h"
#include "spu_state.h"

namespace ps3::spu {

enum class Format : std::uint8_t { RR, RRR, RI7, RI8, RI10, RI16, RI18, CHANNEL, STOP, HINT };
enum class PcUse : std::uint8_t { NEXT, READS, SETS };

struct Instruction {
  const char* name;
  std::uint16_t opcode;
  std::uint8_t opcodeBits;
  Format format;
  PcUse pc;
};

inline constexpr Instruction kInstructions[] = {
#define SPU_INSTRUCTION(function, name, opcode, bits, format, pc, page) {name, opcode, bits, Format::format, PcUse::pc},
#include "spu_instructions.def"
#undef SPU_INSTRUCTION
};

namespace detail {
template <Operation kOperation, PcUse kPc>
inline Answer runAndGoOn(Spu& spu, std::uint32_t word) {
  const Answer answer = kOperation(spu, word);
  if (kPc != PcUse::SETS && answer.outcome == Outcome::Done) goOn(spu);
  return answer;
}
inline Answer notAnInstruction(Spu&, std::uint32_t) { return {Outcome::NotAnInstruction}; }

struct Handler {
  Operation run = notAnInstruction;
  std::int16_t index = -1;  // in kInstructions
};
struct HandlerTable {
  std::array<Handler, 2048> byOpcode{};
  bool overlap = false;
};

// The longest opcodes have 11 bits, so the first 11 bits of a word decide; shorter ones fill several places.
constexpr HandlerTable makeHandlers() {
  HandlerTable table;
  std::int16_t index = 0;
  const auto add = [&](std::uint32_t opcode, unsigned bits, Operation run) {
    const std::uint32_t copies = 1u << (11 - bits);
    for (std::uint32_t i = 0; i < copies; ++i) {
      Handler& h = table.byOpcode[opcode * copies + i];
      if (h.index >= 0) table.overlap = true;
      h = {run, index};
    }
    ++index;
  };
#define SPU_INSTRUCTION(function, name, opcode, bits, format, pc, page) add(opcode, bits, runAndGoOn<function, PcUse::pc>);
#include "spu_instructions.def"
#undef SPU_INSTRUCTION
  return table;
}
inline constexpr HandlerTable kHandlers = makeHandlers();
static_assert(!kHandlers.overlap, "two instructions of the list share an opcode");
}  // namespace detail

// The list's entry for an instruction word, or null. (The optional instructions are found even while they are switched off.)
constexpr const Instruction* identify(std::uint32_t word) {
  const int index = detail::kHandlers.byOpcode[word >> 21].index;
  return index < 0 ? nullptr : &kInstructions[index];
}

// Runs `word` as the instruction at Spu::pc, and leaves the next one's address there.
inline Answer execute(Spu& spu, std::uint32_t word) { return detail::kHandlers.byOpcode[word >> 21].run(spu, word); }

// Goes to the interrupt handler at address 0 if interrupts are on and an event waits (p.251). A translator calls this where it lets
// interrupts in; Spu::pc must hold the address of the next instruction.
inline bool enterInterrupt(Spu& spu) {
  if (!spu.interruptsOn || !spu.door->eventWaiting(spu)) return false;
  spu.interruptReturn = spu.pc;
  spu.interruptsOn = false;
  spu.pc = 0;
  return true;
}

// Does one instruction from local store. An instruction that waits for a channel can still be interrupted; it then runs again after iret.
inline Answer step(Spu& spu) {
  enterInterrupt(spu);
  return execute(spu, fetchInstruction(spu, spu.pc));
}

// Does up to `count` instructions and stops early at the first answer other than Done. `finished`, if given, receives how many were
// carried out; a stop or a halt counts, an instruction that changed nothing doesn't.
inline Answer run(Spu& spu, std::uint64_t count, std::uint64_t* finished = nullptr) {
  Answer answer;
  std::uint64_t n = 0;
  while (n < count) {
    answer = step(spu);
    if (answer.outcome == Outcome::Done) {
      ++n;
      continue;
    }
    if (answer.outcome == Outcome::Stopped || answer.outcome == Outcome::Halted) ++n;
    break;
  }
  if (finished != nullptr) *finished = n;
  return answer;
}

}  // namespace ps3::spu
