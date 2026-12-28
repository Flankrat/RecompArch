/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The one thing a TurboGrafx-16 game's library exports, and what it answers. Included by the console's family and by the
 * library (pce_game.h). */
#ifndef RECOMPARCH_PCE_LIBRARY_H
#define RECOMPARCH_PCE_LIBRARY_H

#include <stdint.h>

/* One more whenever PceCodeBus, Huc6280 or Huc6280Block changes */
#define PCE_LIBRARY_ABI 1
#define PCE_LIBRARY_EXPORT "recomp_pce_game"

typedef struct PceGame
{
    uint32_t abi, file_size, file_crc32; /* the game file it was made from */
    uint32_t count;
    const struct Huc6280Block* blocks;
} PceGame;

/* NULL if the library was made for another program version */
typedef const PceGame* (*PceGetGame)(uint32_t abi);

#endif
