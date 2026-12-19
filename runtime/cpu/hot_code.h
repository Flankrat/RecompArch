// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Pieces of the game's code compiled while it plays (cpu/hot_code.cpp, tools/hot_entry.py).
//
// The game reached an address its library has no way in at: a return point a longjmp-like jump
// resumes that has no continuation, or a jump through a register or a function pointer into the
// middle of a function. Before, the interpreter ran it every time until the game's code was built
// again (the address is noted for that build, recomp_discovered.txt, as before). Now the build
// kit compiles that function, entered at that address, into a small library of its own in the
// background (the interpreter runs it meanwhile, once or a few times), and from then on it runs
// recompiled. The piece is kept in the game's build folder (hot/<library stamp>/), so the next
// session loads it at once, until the game's library is built again (which then has it).
// In the fully native mode the game waits for the piece instead of interpreting.
#include "ppc_context.h"

#include <cstdint>

// The piece for this address of the release being played (a return point's continuation, or
// the function entered there), or null: not compiled yet (then its compile is started in the
// background, once) or it can't be (no build kit, a module's code, code that doesn't compile
// on its own). wait: in the fully native mode, wait for the compile instead of returning null.
PPCFunc HotCode_Find(uint32_t addr, bool wait);
// The same for an address in a code module (cpu.h Cpu_ModuleAt: the module linked there now and
// where the address is in it as recompiled): kept by module, since several modules take turns at
// one place
PPCFunc HotCode_FindModule(const char* module, uint32_t at, bool wait);
// For the interpreter (interpreter.cpp INTERP_ESCAPE), at a loop's head or a return target it
// reaches: the piece for that address if it is loaded, else null, and never waits. The first
// time it sees an address of main.dol's code that isn't a function start, it asks for its piece
// (once), so the interpreter goes back into recompiled code there as soon as it is compiled.
// The same for the code of a recompiled module linked there now (cpu.h Cpu_ModuleAt; its piece
// by module, HotCode_FindModule), looked up again whenever the modules in memory change.
PPCFunc HotCode_Escape(uint32_t addr);
// Code the game loaded its own way into RAM (not main.dol's, not a module the build knows:
// Rogue Leader's and Rebel Strike's, which they load and call through a pointer), entered at
// addr: the piece compiled from its bytes as they are in memory now (tools/hot_entry.py
// --image), or null while it compiles (in the background, once per version of the code;
// wait: the fully native mode waits) or when it can't be. A piece is used only while its
// function's bytes in memory are still the ones it was compiled from (checked each time: a
// game that loads other code there later gets another piece). The disc's own code run between
// its programs (its apploader, trailer and stub) has pieces the build made ahead of time
// (tools/disc_loader.py), used on the same terms, even where no piece can be compiled now.
PPCFunc HotCode_FindLoaded(uint8_t* base, uint32_t addr, bool wait);
// HotCode_FindLoaded without asking for a piece: one that is ready for the code at addr now (one
// already used there, or the build's piece of the disc's code), else null
PPCFunc HotCode_FindLoadedReady(uint8_t* base, uint32_t addr);
// Whether pieces can be compiled here (a build kit next to the program, or its source folder)
bool HotCode_Available();
