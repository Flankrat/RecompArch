/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What the C files of a TurboGrafx-16 game's library include (tools/pce/recompile.py, tools/build_rom_code.py). The library holds
 * nothing but this game's functions; they reach the console through their Huc6280's `user` (pce_code.h). */
#ifndef RECOMPARCH_PCE_GAME_H
#define RECOMPARCH_PCE_GAME_H

#ifndef PCE_CODE
#define PCE_CODE
#endif
#include "pce_code.h"
#include "pce_library.h"

/* Seen by the library's other files, not by the program */
#ifdef _WIN32
#define HIDDEN
#else
#define HIDDEN __attribute__((visibility("hidden")))
#endif

#endif
