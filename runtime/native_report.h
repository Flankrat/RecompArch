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
// hw/mmio.cpp: which of the sound registers (the DSP block, 0xCC005000: mailboxes, control,
// ARAM and audio DMA) the game uses, by offset: the report lists them ("dsp registers")
// irq: made while the game's interrupt handlers run; the control register's (0x0A) are then the
// interrupt delivery (the OS's dispatcher seeing which came, the handler acknowledging it):
// counted apart ("irq DSP" line), not as the sound layer's use of the hardware
void NativeReport_DspReg(uint32_t off, bool write, bool irq);
// ... and of the audio interface's (0xCC006C00: its control, volume, sample counter), "airegs"
void NativeReport_AiReg(uint32_t off, bool write);

// cpu/interpreter.cpp: game code instructions the interpreter ran (cheat codes and code mods
// included: they always run there), by the way the interpreter was entered (kind) and where
// (entry): the report lists the places that ran the most, so what keeps a game from being
// fully native has an address (a native sweep, tools in docs/fully-native.md, reads it)
enum NativeInterpKind { kInterpRun, kInterpVector, kInterpPatch, kInterpRest, kInterpKinds };
void NativeReport_Interpreted(int kind, uint32_t entry, uint64_t steps);

// Writes the report now (the watchdog's status line calls it; also at the end of a session)
void NativeReport_Write();
