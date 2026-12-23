/* SPDX-License-Identifier: GPL-3.0-or-later */
/* retro_abi.h: how a game's compiled code is listed, for every small console (Game Boy, NES,
 * SNES, Genesis...). A recompiler writes these tables into the game's library; the program looks
 * code up in them (retro_code.h).
 *
 * Plain C without the C library, like the code itself. What a compiled function is called with is
 * each console's own business (gameboy/gbr_abi.h); here it is only a pointer.
 *
 * Every table belongs to ONE processor of a console: a Genesis library has one for its 68000
 * and one for its Z80. */
#ifndef RECOMP_RETRO_ABI_H
#define RECOMP_RETRO_ABI_H

#include <stdint.h>

typedef void (*RetroFn)(void);   /* cast back to the console's own kind of function */

/* One compiled function. It can be entered at every place listed: place[i] is entry i.
 * place: for code in the cartridge, the offset in the game file (so a bank of it is found
 *        wherever it is mapped); for code in RAM, the address it runs at.
 * state: what else the same bytes' meaning depends on (the 65816's register widths); NULL: 0. */
typedef struct RetroFunc
{
    RetroFn fn;
    const uint32_t* place;
    const uint8_t* state;
    uint32_t count;
} RetroFunc;

/* Code that runs from RAM, known by its contents and never by its address alone: it may be used
 * only while RAM holds these bytes. bytes: as they stood from `address` on; used[i] 0: that byte
 * isn't part of the code (a variable between two routines), so it may differ; NULL: all are. */
typedef struct RetroPiece
{
    uint32_t address;
    uint32_t length;
    const uint8_t* bytes;
    const uint8_t* used;
    RetroFunc func;
} RetroPiece;

#endif
