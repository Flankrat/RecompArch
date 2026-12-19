// SPDX-License-Identifier: GPL-3.0-or-later
// interp_exec.cpp: one instruction on its own through the ported Dolphin handlers (the
// dispatch itself is inline, in interp_exec.h, for the run loop).
#include "interp_exec.h"

InterpStep Interp_Execute(PPCContext& ctx, uint8_t* base, uint32_t pc, uint32_t word)
{
  Interpreter it(ctx, base, pc);
  return Interp_Execute(it, pc, word);
}

