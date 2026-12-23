// SPDX-License-Identifier: GPL-3.0-or-later
//
// The interpreter of the PlayStation 2's main processor: the fallback for code that isn't compiled
// (yet). Simple rather than fast: every instruction is looked up and its function in ee_ops.h
// called, the same function compiled code calls.
#pragma once
#include <cstdint>

#include "ee_ops.h"

namespace ee
{
enum class Flow : uint8_t { PLAIN, BRANCH, LIKELY, JUMP, JUMPREG, TRAP };

struct OpInfo
{
    const char* name;
    uint32_t mask, value;
    Flow flow;
};
// The instruction a word is, or nullptr when the processor has no such one.
const OpInfo* Decode(uint32_t word);
// The address a BRANCH, LIKELY or JUMP instruction at `pc` goes to.
uint32_t BranchTarget(uint32_t word, uint32_t pc);

// Runs from s.pc up to and including the next instruction that may leave the straight line (a branch
// with its delay slot, a jump, a trap). Returns how many instructions that was; 0: s.pc holds
// something that isn't an instruction, and s.trap was called with Trap::Unimplemented.
uint32_t InterpretBlock(State& s);
} // namespace ee
