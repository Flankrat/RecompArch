/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What the C files of a Master System, Game Gear or SG-1000 game's library include (tools/sms/recompile.py, tools/build_rom_code.py).
 * The library holds nothing but this game's functions; they reach the console through their Z80's `user` (sms_code.h). */
#ifndef RECOMPARCH_SMS_GAME_H
#define RECOMPARCH_SMS_GAME_H

#ifndef SMS_CODE
#define SMS_CODE
#endif
#include "sms_code.h"
#include "sms_library.h"

/* Seen by the library's other files, not by the program */
#ifdef _WIN32
#define HIDDEN
#else
#define HIDDEN __attribute__((visibility("hidden")))
#endif

#endif
