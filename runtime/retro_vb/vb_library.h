/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The one thing a Virtual Boy game's library exports and what it answers. Included by the program and by the library
 * (vb_game.h). The library's code reaches the console through V810::user, a VbBus (vb_bus.h): it needs nothing else. */
#ifndef RECOMPARCH_VB_LIBRARY_H
#define RECOMPARCH_VB_LIBRARY_H

#include <stdint.h>

/* One more whenever VbGame, V810, V810Block or VbBus changes, or what the code may expect of the console */
#define VB_LIBRARY_ABI 1
#define VB_LIBRARY_EXPORT "recomp_vb_game"

typedef struct VbGame
{
    uint32_t abi, file_size, file_crc32; /* the game file it was made from */
    uint32_t count;
    const struct V810Block* blocks;      /* sorted by address */
} VbGame;

/* NULL if the library was made for another program version */
typedef const VbGame* (*VbGetGame)(uint32_t abi);

#endif
