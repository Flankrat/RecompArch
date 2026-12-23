/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The one thing a Genesis game's library exports, and what it answers. Included by the program and by
 * the library (sega_game.h). */
#ifndef RECOMPARCH_SEGA_LIBRARY_H
#define RECOMPARCH_SEGA_LIBRARY_H

#include "sega_cpu.h"

/* One more whenever SegaHost, SegaGame, SegaCpuBus, M68k, Z80 or the block tables change */
#define SEGA_LIBRARY_ABI 2
#define SEGA_LIBRARY_EXPORT "recomp_sega_game"

typedef struct SegaGame
{
    uint32_t abi, rom_size, rom_crc32; /* the game file it was made from */
    uint32_t m68k_count, z80_count;
    const struct M68kBlock* m68k; /* sorted by address */
    const struct Z80Block* z80;   /* the same; an address may occur more than once. Without a function (run 0,
                                   * size 0): an instruction the program itself changes, left to the interpreter */
} SegaGame;

/* NULL if the library was made for another program version. `host` has to stay. */
typedef const SegaGame* (*SegaGetGame)(uint32_t abi, const SegaHost* host);

#endif
