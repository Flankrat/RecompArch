// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What a Wii U game's recompiled code asks of the program (ppc_context.h PPC_HOST_FUNCS), in the Wii U's
// way, and the interpreter for the code nobody recompiled: a jump into the middle of a function, code
// the analysis didn't find, code the game made itself. The instructions' meaning is the one the
// GameCube/Wii interpreter has (../cpu/interp, Dolphin's); only what three cores and the operating
// system change is here, the same things as in tools/cafe_recomp.py.
#include "cafe_base.h"

namespace cafe
{
// A call by the system of the function at a guest address: recompiled, one of ours, or interpreted. It has
// to come back here: there is no function of the game around it that a jump could go on in.
void CallGuest(PPCContext& cpu, uint32 address);
// Runs code from espresso(cpu).target on until it returns, as a recompiled function does.
void Interpret(PPCContext& __restrict cpu, uint8_t* __restrict base);
// The rest of a function that a jump out of its callees goes on in (ppc_espresso.h ESPRESSO_CAME_BACK):
// from cpu.lr until it returns. entrySp: what r1 was when it began.
void GoOnAtLr(PPCContext& cpu, uint32 entrySp);
// Addresses the interpreter was started at, for the next build of the game (each once)
std::vector<uint32> InterpretedCode();

namespace host
{
void Trap(PPCContext& cpu, uint32 address, uint32 conditions, uint32 a, uint32 b);
bool Illegal(PPCContext& cpu, uint32 address, uint32 word);
void LoadString(PPCContext& cpu, uint8* base, uint32 address, uint32 firstRegister, uint32 count);
void StoreString(PPCContext& cpu, uint8* base, uint32 address, uint32 firstRegister, uint32 count);
uint32 ReadRegister(PPCContext& cpu, uint32 number);
void WriteRegister(PPCContext& cpu, uint32 number, uint32 value);
}
}
