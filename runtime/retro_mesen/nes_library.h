/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The one thing an NES game's library exports, and what it answers. Included by the program and by the
 * library (nes_game.h). */
#ifndef RECOMPARCH_NES_LIBRARY_H
#define RECOMPARCH_NES_LIBRARY_H

#include <stdint.h>

/* One more whenever NesCodeBus, M6502 or M6502Block changes */
#define NES_LIBRARY_ABI 1
#define NES_LIBRARY_EXPORT "recomp_nes_game"

typedef struct NesGame
{
    uint32_t abi, file_size, file_crc32; /* the game file it was made from */
    uint32_t count;
    const struct M6502Block* blocks;
} NesGame;

/* NULL if the library was made for another program version */
typedef const NesGame* (*NesGetGame)(uint32_t abi);

#endif
