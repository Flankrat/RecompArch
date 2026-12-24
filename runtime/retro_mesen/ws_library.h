/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The one thing a WonderSwan game's library exports, and what it answers. Included by the program and by the library
 * (ws_game.h). */
#ifndef RECOMPARCH_WS_LIBRARY_H
#define RECOMPARCH_WS_LIBRARY_H

#include <stdint.h>

/* One more whenever WsGame, WsCodeBus, V30 or V30Block changes, or what the code may expect of the console */
#define WS_LIBRARY_ABI 1
#define WS_LIBRARY_EXPORT "recomp_ws_game"

typedef struct WsGame
{
    uint32_t abi, file_size, file_crc32; /* the game file it was made from */
    uint32_t count;
    const struct V30Block* blocks;
} WsGame;

/* NULL if the library was made for another program version */
typedef const WsGame* (*WsGetGame)(uint32_t abi);

#endif
