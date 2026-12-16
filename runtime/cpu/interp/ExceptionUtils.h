// Copyright 2018 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// Modified for RecompArch (lane 6, 2026-12): adapted to PPCContext through interp_state.h;
// GenerateProgramException records the cause for the execute function (interp_exec.cpp),
// which delivers a floating-point program exception through the runtime's
// ppc_fp_program_exception and turns an illegal or privileged instruction into "not an
// instruction". Alignment and DSI exceptions are not delivered (RecompArch has no path for
// them and recompiled code ignores them; their callers' checks are constant false, see
// interp_state.h): the two functions stay for the handlers' text and record nothing.

#pragma once

#include "interp_state.h"

enum class ProgramExceptionCause : u32
{
  FloatingPoint = 1 << (31 - 11),
  IllegalInstruction = 1 << (31 - 12),
  PrivilegedInstruction = 1 << (31 - 13),
  Trap = 1 << (31 - 14),
};

inline void GenerateAlignmentException(PowerPC::PowerPCState& ppc_state, u32 address)
{
  (void)ppc_state;
  (void)address;
}

inline void GenerateDSIException(PowerPC::PowerPCState& ppc_state, u32 address)
{
  (void)ppc_state;
  (void)address;
}

inline void GenerateProgramException(PowerPC::PowerPCState& ppc_state, ProgramExceptionCause cause)
{
  ppc_state.program_exception |= static_cast<u32>(cause);
}
