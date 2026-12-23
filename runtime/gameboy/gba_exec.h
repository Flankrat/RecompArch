/* SPDX-License-Identifier: GPL-3.0-or-later */
/* gba_exec.h: runs a Game Boy Advance game's compiled code on mGBA's hardware.
 *
 * mGBA (MPL-2.0) supplies everything but the processor's work on the game's own code: picture, sound,
 * timers, DMA, cartridge, link port, and its own replacement for the console's system calls (no
 * console file is needed). This takes the place of its processor loop, ARMRunLoop: where the game's
 * code was compiled (tools/gameboy/gba_recomp.py) that runs, everywhere else (code in RAM, the system
 * calls' own code) mGBA's interpreter does. Both use the same registers and the same clock, so either
 * can take over between any two instructions. mGBA itself isn't changed. */
#ifndef RECOMP_GBA_EXEC_H
#define RECOMP_GBA_EXEC_H

#include "gba_abi.h"
#include "../retro/retro_code.h"

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

struct GBA;
typedef struct GbaExec GbaExec;

/* Instructions by who ran them, and why the interpreter had to */
typedef struct GbaStats
{
    uint64_t compiled;
    uint64_t handed;        /* compiled code gave them to the interpreter: system calls, mode changes     */
    uint64_t interp_rom;    /* ROM code the recompiler hadn't found                                       */
    uint64_t interp_ram;    /* code in RAM                                                                */
    uint64_t interp_bios;   /* mGBA's replacement for the system: interrupts' way in and out, some calls */
    uint64_t entered;       /* how often compiled code was entered from the loop                          */
} GbaStats;

/* gba: with the ROM loaded that the code was made from. NULL (and why): the code doesn't fit it.
 * game NULL: the interpreter runs everything. It may be made at any time, also when the cartridge's clock or a cheat has
 * changed mGBA's copy of the ROM already.
 *
 * The ROM may change while it runs. As soon as one compiled instruction is no longer what the ROM holds, the interpreter runs
 * everything, and compiled code goes on when the old bytes are back. What mGBA changes itself (cheats, at a picture's end) is
 * noticed. Whoever writes to the ROM at another moment calls GbaExec_RomChanged() afterwards. */
GbaExec* GbaExec_Create(struct GBA* gba, const GbaGame* game, const char** why);
void GbaExec_Destroy(GbaExec* x);
void GbaExec_RomChanged(GbaExec* x);
/* Whether the interpreter runs everything because of that */
bool GbaExec_RomIsOther(const GbaExec* x);

/* In place of ARMRunLoop: runs until the console's clock has something to do, and does that. */
void GbaExec_RunLoop(GbaExec* x);
/* The part of it before the clock: one stay in compiled code, or one interpreted instruction. Returns how
 * many instructions ran; 0: the clock has to move on first (GbaExec_Events). For tests. */
uint32_t GbaExec_RunSome(GbaExec* x);
void GbaExec_Events(GbaExec* x);

const GbaStats* GbaExec_Stats(GbaExec* x);
/* The compiled code's tables, and what ran without being compiled ("arm7" in the game's list) */
RetroCode* GbaExec_Code(GbaExec* x);

#ifdef __cplusplus
}
#endif
#endif
