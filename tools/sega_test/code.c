/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The test program, recompiled by make_code.py. A game's library is built the same way. */
#include "sega_m68k_bus.h"
#include "sega_z80_bus.h"

#include "m68k/m68k_blocks.h"
#include "z80/z80_blocks.h"

#include "sega_crc.h"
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

/* No game is known that makes BlastEm give up in the middle of a picture, so a function of ours does. */
void fatal_error(char* format, ...);
int sega_test_armed;
static void gives_up(M68k* c)
{
    (void)c;
    if (sega_test_armed)
        fatal_error("made up by the test");
}
void sega_test_use_giving_up(const unsigned char* rom, unsigned place, unsigned size)
{
    static M68kBlock block[1];
    uint32_t crc = SEGA_CRC_START, i;
    for (i = 0; i < size; i++)
        crc = sega_crc_byte(crc, rom[place + i]);
    block[0] = (M68kBlock){place, gives_up, place, size, sega_crc_end(crc)};
    sega_m68k_use_blocks(block, 1);
    sega_z80_use_blocks(0, 0);
}
