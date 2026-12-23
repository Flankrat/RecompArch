// Copyright 2026 Flankrat
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The DSP's code recompiled ahead of time (tools/dsp_recomp.py): part of the experimental fully
// native mode (docs/fully-native.md). A recompiled program covers the DSP addresses of the code
// it was made from; while the DSP's memory holds exactly that code (its CRC-32 matches), the
// interpreter's Step runs its instructions through it (DSPInterpreter.cpp) and runs any other
// address itself. Off unless turned on (Aot::SetEnabled: the fully native setting, or
// RECOMP_DSP_AOT=1).
#include <cstddef>
#include <cstdint>

#include "aot/dsp_aot_view.h"

namespace DSP
{
struct SDSP;
namespace Interpreter
{
class Interpreter;
}

namespace Aot
{
// Runs the instruction at s.pc (as Interpreter::Step's fetch and execute); false: not covered
using ExecFn = bool (*)(Interpreter::Interpreter& I, SDSP& s);
// Runs up to budget instructions in a row, each as one Step (stage 3; aot/dsp_aot_view.h
// FreeRunFn): how many ran
using RunFn = int (*)(Interpreter::Interpreter& I, SDSP& s, int budget, u16 end);

struct Program
{
    const char* name;
    uint16_t base;    // DSP address of its first word: 0x0000 (instruction RAM) or 0x8000 (ROM)
    uint16_t size;    // in words
    uint32_t crc;     // CRC-32 of those words as big-endian bytes
    ExecFn exec;
    RunFn run = nullptr;
};

extern bool g_enabled;

void SetEnabled(bool on);
// A recompiled program built into the program: used whenever the DSP's memory holds the code it
// was made from.
void Register(const Program& p);
// A recompiled microcode from a game's code library (tools/dsp_recomp.py --freestanding): the same,
// run on the DSP's state through a View (aot/dsp_aot_view.h).
void RegisterFree(const FreeProgram& p);
// The same with its Run (stage 3: a library made with it lists FreeProgram2). stopsAtMail: its runs end after
// a mailbox access (RecompGame_DspPrograms3); those of a library made before Dec 22 2026 go on.
void RegisterFree2(const FreeProgram2& p, bool stopsAtMail);
// Whether every registered program's runs end after a mailbox access (Interpreter::RunPieces needs it)
bool RunsStopAtMail();
// Forgets every registered program (another game's library is loaded; tests)
void ClearPrograms();
// Code was loaded into instruction RAM (DSP DMA of code, DSPHost CodeLoadedAt): words words at
// word address base. Picks the recompiled program made from that code: one made from exactly it
// (by CRC-32, or the same words), or from code that starts with it (a microcode found in
// main.dol at build time, made from up to a whole instruction RAM: tools/dsp_recomp.py
// find_microcode), which then covers only the part loaded.
void IramLoaded(SDSP& s, u16 base, u32 words);
// Instruction RAM was written: no recompiled program is known to match it until IramLoaded
void IramChanged();
// Whether a recompiled program matches the instruction RAM now (after IramLoaded)
bool IramCovered();
// How many instructions ran recompiled / in the interpreter since the start (statistics, tests).
uint64_t CompiledSteps();
uint64_t InterpretedSteps();

bool ExecSlow(Interpreter::Interpreter& I, SDSP& s);
int RunSlow(Interpreter::Interpreter& I, SDSP& s, int budget);
// Up to budget Steps in a row through the recompiled code covering s.pc (Interpreter::RunCycles):
// how many ran; 0: none (the mode is off, the code isn't covered, or an exception is pending)
inline int Run(Interpreter::Interpreter& I, SDSP& s, int budget)
{
    return g_enabled ? RunSlow(I, s, budget) : 0;
}
// The hook in Interpreter::Step: cheap when the mode is off.
inline bool Exec(Interpreter::Interpreter& I, SDSP& s)
{
    return g_enabled && ExecSlow(I, s);
}
}  // namespace Aot
}  // namespace DSP
