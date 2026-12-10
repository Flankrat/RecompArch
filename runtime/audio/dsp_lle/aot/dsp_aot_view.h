// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// What recompiled DSP code in a game's library (tools/dsp_recomp.py --freestanding) gets from
// the program: the DSP's state where the program keeps it (its SDSP, Core/DSP/DSPCore.h) and the
// few things only the program can do (the hardware registers at 0xFFxx, an instruction's size).
// Plain C data and function pointers: the game's library is built without the C++ library
// (tools/build_game_dll.py), so it can't call the program's DSP code directly. The program fills
// one View for its DSP (aot/dsp_aot.cpp); the library's code works on that state through it
// (aot/dll_shim/Core/DSP/DSPCore.h), with the interpreter's own instruction handlers
// (Interpreter/DSPIntInline.h), so it does exactly what the interpreter does.
#include "Core/DSP/DSPCoreDefs.h"

namespace DSP::Aot
{
struct View
{
    DSP_Regs* r;
    u16* pc;
    u16* control_reg;
    u8* reg_stack_ptrs;
    u16 (*reg_stacks)[DSP_STACK_DEPTH];
    u16* iram;
    u16* dram;
    u16* irom;
    u16* coef;
    void* sdsp;                                         // the program's SDSP, for the calls below
    u16 (*read_ifx)(void* sdsp, u16 address);           // SDSP::ReadIFX
    void (*write_ifx)(void* sdsp, u16 address, u16 v);  // SDSP::WriteIFX
    u16 (*insn_size)(u16 word);                         // GetOpTemplate(word)->size
};

// Runs the instruction at *v->pc (as Interpreter::Step's fetch and execute); false: not covered
using FreeExecFn = bool (*)(View* v);

// What a game's library lists (RecompGame_DspPrograms, runtime/cpu/game_dll.cpp): its
// recompiled microcode, each with the CRC-32 of the words it was made from
struct FreeProgram
{
    const char* name;
    u16 base;
    u16 size;
    u32 crc;
    FreeExecFn exec;
    const u16* words;   // the size words it was made from (a game's upload matches a prefix)
};
}  // namespace DSP::Aot
