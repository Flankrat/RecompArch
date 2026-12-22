/* SPDX-License-Identifier: GPL-3.0-or-later */
/* gb_exec.h: runs a Game Boy game's compiled code on SameBoy's hardware.
 *
 * SameBoy (Expat licence) supplies the picture, sound, timers, cartridge and DMA. This replaces
 * only its processor loop: where the game's code was compiled (tools/gameboy/gb_recomp.py), the
 * compiled code runs; everywhere else (code in RAM, HALT, interrupts being taken, during a sprite
 * DMA) SameBoy's own interpreter does. Both use the same registers, so either can take over
 * between any two instructions. */
#ifndef RECOMP_GB_EXEC_H
#define RECOMP_GB_EXEC_H

#include "gbr_abi.h"
#include "gb.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GbrExec GbrExec;

/* What ran: instructions by who ran them, and why the interpreter had to */
typedef struct GbrStats
{
    uint64_t compiled;
    uint64_t interp_ram;     /* code outside the ROM (sprite DMA routines in HRAM, loaders) */
    uint64_t interp_rom;     /* ROM code the recompiler hadn't found (see GbrExec_Missed)    */
    uint64_t interp_event;   /* HALT, STOP, taking an interrupt, EI's delay, during DMA      */
    uint64_t waiting;        /* steps asleep in HALT or STOP: no instruction runs, nothing to compile */
    uint64_t entered;        /* how often compiled code was entered                          */
} GbrStats;

/* gb: loaded with the ROM the code was made from. NULL (and why): the code doesn't fit it.
 * game NULL: the interpreter runs everything (the comparison and the fallback). */
GbrExec* GbrExec_Create(GB_gameboy_t* gb, const GbrGame* game, const char** why);
void GbrExec_Destroy(GbrExec* x);

/* Runs until a picture is finished or max_instructions have run (0: no limit); returns 1 when a
 * picture was finished. Use it in place of GB_run. */
int GbrExec_Run(GbrExec* x, uint64_t max_instructions);

const GbrStats* GbrExec_Stats(const GbrExec* x);

/* ROM addresses that ran but weren't compiled: calls fn once per address where the interpreter
 * entered such code, for gb_recomp.py --entries. */
void GbrExec_Missed(const GbrExec* x, void (*fn)(void* user, uint32_t bank, uint16_t addr), void* user);

/* Tests: called between every two instructions, whoever runs them, with the processor's state
 * complete. Must not run the console. */
void GbrExec_OnInstruction(GbrExec* x, void (*fn)(void* user, int compiled), void* user);

#ifdef __cplusplus
}
#endif
#endif
