/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What the C files of an NES game's library include (tools/nes/recompile.py, tools/build_rom_code.py). The library holds
 * nothing but this game's functions; they reach the console through their M6502's `user` (nes_code.h). */
#ifndef RECOMPARCH_NES_GAME_H
#define RECOMPARCH_NES_GAME_H

#ifndef NES_CODE
#define NES_CODE
#endif
#include "nes_code.h"
#include "nes_library.h"

/* Seen by the library's other files, not by the program */
#ifdef _WIN32
#define HIDDEN
#else
#define HIDDEN __attribute__((visibility("hidden")))
#endif

#endif
