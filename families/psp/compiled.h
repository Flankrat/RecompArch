// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: the game's recompiled code in the running console (compiled.cpp). The first part is called from
// PPSSPP's own files (tools/psp/ppsspp_cuts.py), the second by psp_base.cpp.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

class MIPSState;
struct PspLibrary;

// Plays until console time `until` (in ticks), or until something stops the console. Compiled code where there is
// some, PPSSPP's interpreter for the rest
int recomp_psp_run(MIPSState *mips, uint64_t until);
// New bytes may be in memory there: compiled functions are compared with it again before they run
void recomp_psp_code_changed(uint32_t address, uint32_t size);
// The system has put a module into memory. info: where its info block is
void recomp_psp_module_loaded(const char *name, uint32_t info, uint32_t block, uint32_t block_size);

namespace psp_compiled
{
enum class Use { Compiled, Interpret /* the same looks at the time, but no compiled code: to compare the two */ };
// Before the console starts. library may be null
void begin(const PspLibrary *library, Use use);
void end();

struct Counts
{
    uint64_t compiled_cycles, interpreted_cycles;   // the game's own instructions, in processor cycles
    uint64_t interpreted;                           // instructions the interpreter ran
    uint64_t replaced;                              // calls of functions PPSSPP does itself (memcpy and the like)
    uint64_t system_calls;
    uint32_t modules, modules_compiled;             // loaded so far; how many of them the library has code for
};
Counts counts();
// Places the game jumped to that weren't compiled, as "module address" with the address the module is built for
std::vector<std::string> missed();
}
