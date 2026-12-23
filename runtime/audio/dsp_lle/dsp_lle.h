// SPDX-License-Identifier: GPL-3.0-or-later
// The DSP emulated at the instruction level ("LLE"), with Dolphin's DSP interpreter (the files
// under Core/DSP here, see README.md): its boot ROM and the game's own microcode run as they are,
// instead of our high-level AX/Zelda code (hw/dsp.cpp). For the games Dolphin runs with
// DSPHLE = False (dolphin_flags.h DF_DSP_LLE; test aid RECOMP_DSP_LLE=1 / 0 for any game).
// As Dolphin's DSPLLE (HW/DSPLLE/DSPLLE.cpp): the CPU's DSP registers (mailboxes, the control
// register's DSP bits) go to it, and it runs in slices of the CPU's time (DSPLLE_Update).
#pragma once
#include <string>
#include <cstdint>

// true when this game's DSP is emulated at the instruction level (set by DSPLLE_Init)
bool DSPLLE_Active();
// Starts it, as Dolphin's DSPLLE::Initialize: the free DSP ROMs (Dolphin's), reset. wii: the DSP's
// external reads go to MEM2 / MEM1 instead of the GameCube's ARAM. false if it can't run.
bool DSPLLE_Init(bool wii);

// the mailboxes (cpuMailbox: CPU -> DSP, else DSP -> CPU)
uint16_t DSPLLE_ReadMailHigh(bool cpuMailbox);
uint16_t DSPLLE_ReadMailLow(bool cpuMailbox);
void DSPLLE_WriteMailHigh(uint16_t v);   // (the CPU's mailbox; the CPU can't write the DSP's)
void DSPLLE_WriteMailLow(uint16_t v);

// The control register's DSP bits (0x0C07: reset, assert interrupt, halt, init code, init)
uint16_t DSPLLE_ReadControl();
uint16_t DSPLLE_WriteControl(uint16_t v);

// The DSP runs for this many of the CPU's cycles (it runs at a sixth of the CPU clock)
void DSPLLE_Update(int cpuCycles);
// The DSP runs ahead: as DSPLLE_Update(piece) again and again until enough() is true before one, at
// most cpuCycles in all, but without stopping at each piece's end. What it used. enough() may
// look at the mailboxes and at DSPLLE_Waiting (Interpreter::RunPieces).
int DSPLLE_RunAhead(int cpuCycles, int piece, bool (*enough)());
// Whether the DSP can only go on once the CPU does something: it is halted, or in one of its
// idle loops (Dolphin's DSP analyzer, CODE_IDLE_SKIP: polling a mailbox), with no interrupt or
// exception pending for it. Running it then only spins in that loop (hw/dsp.cpp parks it).
bool DSPLLE_Waiting();
// For a hang report: the DSP's pc, control register, mailboxes and whether it waits for the CPU
// (read without stopping it: the DSP's thread may be running it, so it is a snapshot)
std::string DSPLLE_DebugLine();

// The recompiled DSP microcode of the game's code library (its RecompGame_DspPrograms, a list
// of DSP::Aot::FreeProgram pointers ending with null; runtime/cpu/game_dll.cpp), replacing the
// previous library's; null: none. Used while the instruction RAM holds the code each was made
// from (aot/dsp_aot.h), in the fully native mode (or RECOMP_DSP_AOT=1).
// version: 1 for that list; 2 and 3 for one of DSP::Aot::FreeProgram2 (RecompGame_DspPrograms2, and
// RecompGame_DspPrograms3, whose runs end after a mailbox access)
void DSPLLE_SetGamePrograms(const void* const* programs, int version);
// how many recompiled microcodes the game's code library has (DSPLLE_SetGamePrograms)
int DSPLLE_GameProgramCount();
