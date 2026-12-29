/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The one thing a Nintendo 64 game's library exports, and what it answers. Included by the console and by the library, which
 * tools/n64/recompile.py writes (its n64_library.h comes before vr4300_run.h's tables). */
#ifndef RECOMPARCH_N64_LIBRARY_H
#define RECOMPARCH_N64_LIBRARY_H

#include "vr4300_run.h"

/* One more whenever N64Cpu, N64Piece or what they mean changes (vr4300_ops.h, vr4300_run.h) */
#define N64_LIBRARY_ABI 1
#define N64_LIBRARY_EXPORT "recomp_n64_game"

typedef struct N64Game
{
    uint32_t abi;
    uint32_t file_size, file_crc32;      /* the game file it was made from, as the player gave it */
    uint32_t count;
    const N64Piece* const* pieces;
} N64Game;

/* 0 if the library was made for another program version */
typedef const N64Game* (*N64GetGame)(uint32_t abi);

#endif
