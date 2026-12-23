/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What a Genesis game's compiled library and the program agree on. The library
 * (tools/genesis/md_recomp.py, tools/build_rom_code.py) holds nothing but this game's functions; it
 * calls the console through the table it is given (SegaHost, sega_cpu.h). */
#ifndef RECOMPARCH_SEGA_GAME_H
#define RECOMPARCH_SEGA_GAME_H

#ifndef SEGA_GAME_LIBRARY
#define SEGA_GAME_LIBRARY
#endif
#include "sega_m68k_bus.h"
#include "sega_z80_bus.h"

#include "m68k/m68k_blocks.h"
#include "z80/z80_blocks.h"
#include "sega_library.h"

/* Seen by the library's other files, not by the program */
#ifdef _WIN32
#define HIDDEN
#else
#define HIDDEN __attribute__((visibility("hidden")))
#endif

#endif
