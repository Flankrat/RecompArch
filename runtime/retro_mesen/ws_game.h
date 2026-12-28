/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What the C files of a WonderSwan game's library include (tools/ws/recompile.py). The library holds nothing but this game's
 * functions; they reach the console through their V30's `user` (ws_code.h). */
#ifndef RECOMPARCH_WS_GAME_H
#define RECOMPARCH_WS_GAME_H

#ifndef WS_CODE
#define WS_CODE
#endif
#include "ws_code.h"
#include "ws_library.h"

/* Seen by the library's other files, not by the program */
#ifdef _WIN32
#define HIDDEN
#else
#define HIDDEN __attribute__((visibility("hidden")))
#endif

#endif
