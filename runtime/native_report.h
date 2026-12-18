// SPDX-License-Identifier: GPL-2.0-or-later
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
// hw/mmio.cpp Lowered*: one access the game's own code made to a block's register through the
// block's accessor directly (tools/recomp.py hw_target): not counted in the "hw" lines but in
// "lowered <block> <reads> <writes> <per second>", the game's code reaching the device natively
void NativeReport_Lowered(int block, bool write);
// hw/mmio.cpp: which of the sound registers (the DSP block, 0xCC005000: mailboxes, control,
// ARAM and audio DMA) the game uses, by offset: the report lists them ("dsp registers")
// irq: made while the game's interrupt handlers run; the control register's (0x0A) are then the
// interrupt delivery (the OS's dispatcher seeing which came, the handler acknowledging it):
// counted apart ("irq DSP" line), not as the sound layer's use of the hardware
// (low: a lowered access, NativeReport_Lowered: the "irq DSP" line takes it out of the
// "lowered DSP" line instead of the "hw DSP" one)
void NativeReport_DspReg(uint32_t off, bool write, bool irq, bool low = false);
// ... and of the audio interface's (0xCC006C00: its control, volume, sample counter), "airegs"
void NativeReport_AiReg(uint32_t off, bool write);
// gx/gx_fifo.cpp: one take of the native command port (the game library's staged pipe stores,
// up to 32 bytes: hw/mmio.cpp gx_pipe_flush), toRam when it was recorded into RAM (a display
// list being built, a FIFO redirect) rather than sent to the GPU thread. Not a hardware access:
// the "graphics" line counts them, and says "native-command-layer" while the game writes no
// command bytes through the old hardware path (a GXFIFO register store from code the
// recompiler couldn't see as a pipe store: the "hw GXFIFO" line)
void NativeReport_GxPipe(bool toRam);

// cpu/interpreter.cpp: game code instructions the interpreter ran (cheat codes and code mods
// included: they always run there), by the way the interpreter was entered (kind) and where
// (entry): the report lists the places that ran the most, so what keeps a game from being
// fully native has an address (a native sweep, tools in docs/fully-native.md, reads it)
enum NativeInterpKind { kInterpRun, kInterpVector, kInterpPatch, kInterpRest, kInterpKinds };
void NativeReport_Interpreted(int kind, uint32_t entry, uint64_t steps);

// Writes the report now (the watchdog's status line calls it; also at the end of a session)
void NativeReport_Write();
