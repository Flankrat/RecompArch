// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <string>

// Code the game ran that isn't recompiled, so it ran in the (much slower) interpreter.
// Each address is written once to recomp_discovered.txt in the game's data folder (or next
// to the program when playing from a disc image), which tools/build_generated.py reads: a
// main.dol address becomes a function the next build recompiles. The player is told with a
// notice in the corner of the screen (ui/overlay.cpp), so they know to rebuild.
enum class DiscoveredKind
{
    Main,     // main.dol's code: the next build recompiles it
    Module,   // a code module that differs from the recompiled one (e.g. a changed file)
    Loaded,   // code put in memory while playing (a code list's, a module nobody recompiled)
};

// CPU thread: the interpreter is about to run addr (called from lr) for the first time this
// session (the caller remembers which it has seen: this takes a lock and may write the file).
// The middle of a module that runs recompiled is noted as an "entry" of that module (name
// and stand-in address), which the next build makes a function start (tools/patch_sites.py).
void Discovered_Note(uint32_t addr, uint32_t lr, DiscoveredKind kind);
// CPU thread: the game patched an instruction of recompiled code while playing (a plugin
// loader's hook; cpu.cpp ppc_icbi): addr is main.dol's address, or with module the
// module's stand-in address (tools/rel_modules.py). Noted as "patch" so the next build
// checks that instruction at run time (tools/patch_sites.py); the player is told once.
void Discovered_NotePatch(uint32_t addr, uint32_t word, const char* module);
// Whether addr is in main.dol's code (its text sections), i.e. the game's own code the build
// recompiles, not a cheat code's or code the game put in memory itself (the fully native
// mode stops on such code: cpu.cpp NativeMiss).
bool Discovered_InMainCode(uint32_t addr);
// UI thread: the notice to show now (once per new event); false if none.
bool Discovered_TakeNotice(std::string& text);
// Distinct addresses that ran in the interpreter this session.
uint32_t Discovered_Count();
