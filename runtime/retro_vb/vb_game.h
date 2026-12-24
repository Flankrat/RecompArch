/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What the C files of a Virtual Boy game's library include (tools/vb/recompile.py). */
#ifndef RECOMPARCH_VB_GAME_H
#define RECOMPARCH_VB_GAME_H

#include "retro_vb/vb_library.h"
#include "retro_vb/vb_bus.h"
#include "v810/v810_blocks.h"

/* Seen by the library's other files, not by the program */
#ifdef _WIN32
#define HIDDEN
#else
#define HIDDEN __attribute__((visibility("hidden")))
#endif

#endif
