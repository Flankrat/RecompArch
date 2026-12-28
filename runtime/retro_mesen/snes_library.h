/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The one thing a SNES game's library exports, what it is given and what it answers. Included by the program and by the
 * library (snes_game.h). */
#ifndef RECOMPARCH_SNES_LIBRARY_H
#define RECOMPARCH_SNES_LIBRARY_H

#include "w65816/w65816_state.h"

/* One more whenever SnesCodeBus, SnesGame, W65816, W65816Block or what the clock behind W65816.user is changes */
#define SNES_LIBRARY_ABI 1
#define SNES_LIBRARY_EXPORT "recomp_snes_game"

/* How the library's code reaches the console: snes_code.h's functions of the same names */
typedef struct SnesCodeBus
{
    uint32_t (*rd)(W65816* c, uint32_t a);
    void (*rd_known)(W65816* c, uint32_t a);
    void (*wr)(W65816* c, uint32_t a, uint32_t v);
    void (*idle)(W65816* c);
    void (*sync)(W65816* c);
} SnesCodeBus;

typedef struct SnesGame
{
    uint32_t abi, file_size, file_crc32; /* the game file it was made from */
    uint32_t count;
    const struct W65816Block* blocks;
    const uint64_t* instructions; /* so many has the library's code run since it was loaded */
} SnesGame;

/* NULL if the library was made for another program version. `bus` has to stay. */
typedef const SnesGame* (*SnesGetGame)(uint32_t abi, const SnesCodeBus* bus);

#endif
