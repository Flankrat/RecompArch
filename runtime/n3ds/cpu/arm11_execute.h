// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Runs one instruction of the part of the 3DS's instruction set that the Game Boy Advance's and the
// DS's processors don't have: ARMv6 media instructions, exclusive loads and stores (LDREX/STREX),
// the hints, the few CP15 registers a game may touch, and the VFPv2 floating-point unit.
//
// Everything older (ordinary arithmetic, loads and stores, branches, Thumb) belongs to the shared
// ARM front end; that one asks here when it meets an instruction it doesn't know.
#include "arm11_state.h"

namespace n3ds
{
enum class Arm11Result : uint8_t
{
    NotMine,     // an instruction of the shared part (or not an instruction at all); nothing changed
    Done,
    Yield,       // done, and the program says it waits for others (YIELD, WFE, WFI)
    Undefined,   // in this part's space but not something an ARM11 can do in a game; nothing changed
};

// An ARM (32-bit) instruction whose condition has already been checked and holds. Doesn't move the
// PC: r15 holds the instruction's address + 8 on entry.
Arm11Result Arm11_Execute(Arm11State& cpu, Arm11Memory& memory, uint32_t instruction);
// The 16-bit instructions ARMv6 added to Thumb: SXTB/SXTH/UXTB/UXTH, REV/REV16/REVSH, CPS, SETEND
Arm11Result Arm11_ExecuteThumb(Arm11State& cpu, uint16_t instruction);
}   // namespace n3ds
