// SPDX-License-Identifier: GPL-2.0-only
// How much of the console's hardware a game still uses while it plays (docs/fully-native.md):
// the hardware register accesses per part of the console (hw/mmio.cpp counts them), the game
// code the interpreter ran, and how its sound and graphics were made. Written while playing to
// native_report.txt next to recomp_discovered.txt (the installed game's data), where
// tools/build_generated.py reads it back: a part the game still reaches the hardware for isn't
// ready to be made native for that game yet. The measure of how close a game is to a PC port.
#pragma once
#include <cstdint>

// hw/mmio.cpp: one access to a block of hardware registers (its Block order: native_report.cpp
// kBlocks). Counted on the game thread; read by the report from another thread.
void NativeReport_Mmio(int block, bool write);

// cpu/interpreter.cpp: game code instructions the interpreter ran (cheat codes and code mods
// included: they always run there), by the way the interpreter was entered (kind) and where
// (entry): the report lists the places that ran the most, so what keeps a game from being
// fully native has an address (a native sweep, tools in docs/fully-native.md, reads it)
enum NativeInterpKind { kInterpRun, kInterpVector, kInterpPatch, kInterpRest, kInterpKinds };
void NativeReport_Interpreted(int kind, uint32_t entry, uint64_t steps);

// Writes the report now (the watchdog's status line calls it; also at the end of a session)
void NativeReport_Write();
