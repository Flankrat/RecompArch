/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The test program, recompiled by make_code.py, the way a game's library is made: it calls the
 * console through the table only (sega_game.h). */
#define M68K_IMPLEMENT
#define Z80_IMPLEMENT
#include "sega_game.h"

#include "sega_test_code.h"

#include "game.inc"

const SegaHost* sega_host = &sega_host_table;

void sega_test_use_code(int on)
{
    sega_m68k_use_blocks(on ? game_blocks : 0, on ? sizeof(game_blocks) / sizeof(game_blocks[0]) : 0);
    sega_z80_use_blocks(on ? sound_blocks : 0, on ? sizeof(sound_blocks) / sizeof(sound_blocks[0]) : 0);
}

void sega_test_use_own_z80(int on)
{
    sega_m68k_use_blocks(0, 0);
    sega_z80_use_blocks(on ? own_blocks : 0, on ? sizeof(own_blocks) / sizeof(own_blocks[0]) : 0);
}
