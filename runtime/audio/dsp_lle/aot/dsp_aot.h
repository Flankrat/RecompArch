// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// The DSP's code recompiled ahead of time (tools/dsp_recomp.py): part of the experimental fully
// native mode (docs/fully-native.md). A recompiled program covers the DSP addresses of the code
// it was made from; while the DSP's memory holds exactly that code (its CRC-32 matches), the
// interpreter's Step runs its instructions through it (DSPInterpreter.cpp) and runs any other
// address itself. Off unless turned on (Aot::SetEnabled: the fully native setting, or
// RECOMP_DSP_AOT=1).
#include <cstddef>
#include <cstdint>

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

struct Program
{
    const char* name;
    uint16_t base;    // DSP address of its first word: 0x0000 (instruction RAM) or 0x8000 (ROM)
    uint16_t size;    // in words
    uint32_t crc;     // CRC-32 of those words as big-endian bytes
    ExecFn exec;
};

extern bool g_enabled;

void SetEnabled(bool on);
// A recompiled microcode (from a game's code library): used whenever the instruction RAM holds
// the code it was made from.
void Register(const Program& p);
// The instruction RAM was loaded (DSP DMA of code, DSPHost CodeLoaded): picks the recompiled
// program that matches its new content, if any.
void IramLoaded(SDSP& s);
// How many instructions ran recompiled / in the interpreter since the start (statistics, tests).
uint64_t CompiledSteps();
uint64_t InterpretedSteps();

bool ExecSlow(Interpreter::Interpreter& I, SDSP& s);
// The hook in Interpreter::Step: cheap when the mode is off.
inline bool Exec(Interpreter::Interpreter& I, SDSP& s)
{
    return g_enabled && ExecSlow(I, s);
}
}  // namespace Aot
}  // namespace DSP
