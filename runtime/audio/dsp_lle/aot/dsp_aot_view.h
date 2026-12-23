// Copyright 2026 Flankrat
// SPDX-License-Identifier: GPL-3.0-or-later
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
    // (for <name>_Run, stage 3: tools/dsp_recomp.py run_function)
    u8* exceptions;                                     // SDSP::exceptions (pending)
    u64* step_counter;                                  // SDSP's step counter
    const u8* code_flags;                               // the analyzer's flags (loop ends)
};

// Whether SDSP::CheckExceptions would take one of the pending exceptions with this status
// register: the CPU's interrupt (bit 7) always, 1 to 6 only while they are enabled
constexpr bool ExceptionDue(u8 pending, u16 sr)
{
    return pending != 0 && ((pending & 0x80) != 0 || ((pending & 0x7E) != 0 && (sr & SR_INT_ENABLE) != 0));
}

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
// Runs up to budget instructions in a row from *v->pc, each as one Interpreter::Step would
// (stopping before one when an exception has to be taken, at an idle loop, or at an address it doesn't cover or at
// end): how many ran (tools/dsp_recomp.py run_function)
using FreeRunFn = int (*)(View* v, int budget, u16 end);

// The same with it (libraries from before it list FreeProgram only). RecompGame_DspPrograms3 lists programs whose
// runs also stop after a mailbox access; libraries from before that list theirs in RecompGame_DspPrograms2.
struct FreeProgram2
{
    FreeProgram p;
    FreeRunFn run;
};
}  // namespace DSP::Aot
