/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The test program, recompiled by make_code.py. A game's library is built the same way. */
#include "sega_m68k_bus.h"
#include "sega_z80_bus.h"

#include "m68k/m68k_blocks.h"
#include "z80/z80_blocks.h"

#include "sega_test_code.h"

#include "game.inc"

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
