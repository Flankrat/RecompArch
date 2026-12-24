// SPDX-License-Identifier: GPL-3.0-or-later
// ppu_library.h: what a program's compiled code and RecompArch know of each other when the code is a library of
// its own (tools/ps3/build_game.py makes it on the player's PC, lv2_code.cpp loads it).
//
// The library holds the translated functions and nothing else: no C library, no C++ library. What it needs from
// outside (the console's system, the interpreter, a few mathematical functions) it gets through PpuHost, so that
// compiled and interpreted code calculate with the very same functions.
#pragma once

#include "ppu_run.h"

namespace ps3
{
constexpr uint32_t kPpuLibraryVersion = 1; // goes up with every change of these two structures, of Ppu or of what ppu_run.h's words do

struct PpuHost
{
    uint32_t version, state_size; // kPpuLibraryVersion, sizeof(Ppu)
    void (*go_next)(Ppu&);
    // Where the program keeps these functions: they are set only when a console program starts
    void (**system_call)(Ppu&);
    void (**fault)(Ppu&, uint32_t, PpuFault);
    void (**out_of_time)(Ppu&);
    uint64_t (**timebase)();
    double (*fma)(double, double, double);
    float (*fmaf)(float, float, float);
    double (*fmod)(double, double);
    double (*floor)(double);
    double (*ceil)(double);
    double (*trunc)(double);
    double (*exp2)(double);
    double (*log2)(double);
};
struct PpuLibrary
{
    uint32_t version, state_size;
    uint32_t program_size, program_crc; // of the program file it was made from (CRC-32 as in zip files)
    const PpuFunctionEntry* functions;
    uint64_t count;
};
// The library's one function. It always answers; whether the two fit is for the caller to see.
using PpuLibraryGet = const PpuLibrary* (*)(const PpuHost*);
#define PPU_LIBRARY_GET "recomp_ps3_code"
} // namespace ps3
