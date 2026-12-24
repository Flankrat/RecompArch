/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The test program, recompiled by make_code.py, the way a game's library is made: it calls the
 * console through the table only (sega_game.h). */
#define M68K_IMPLEMENT
#define Z80_IMPLEMENT
#include "sega_game.h"

#include "sega_crc.h"
#include "sega_test_code.h"

#include "game.inc"

const SegaHost* sega_host = &sega_host_table;

void sega_test_use_code(int on)
{
    sega_m68k_use_blocks(on ? game_blocks : 0, on ? sizeof(game_blocks) / sizeof(game_blocks[0]) : 0);
    sega_z80_use_blocks(on ? sound_blocks : 0, on ? sizeof(sound_blocks) / sizeof(sound_blocks[0]) : 0);
}

void sega_test_use_own_z80(int how)
{
    sega_m68k_use_blocks(0, 0);
    if (how == 2)
        sega_z80_use_blocks(kept_blocks, sizeof(kept_blocks) / sizeof(kept_blocks[0]));
    else if (how == 3)
        sega_z80_use_blocks(busy_blocks, sizeof(busy_blocks) / sizeof(busy_blocks[0]));
    else
        sega_z80_use_blocks(how ? own_blocks : 0, how ? sizeof(own_blocks) / sizeof(own_blocks[0]) : 0);
}

/* Two 68000 functions with one start, the second longer: never entered (their crc fits nothing), only their lengths
 * matter, for the map of what is compiled. */
static void never_entered(M68k* c) { (void)c; }
void sega_test_use_two_starts(unsigned place, unsigned shorter, unsigned longer)
{
    static M68kBlock two[2];
    two[0] = (M68kBlock){place, never_entered, place, shorter, 0};
    two[1] = (M68kBlock){place, never_entered, place, longer, 0};
    sega_m68k_use_blocks(two, 2);
    sega_z80_use_blocks(0, 0);
}

/* No game is known that makes BlastEm give up in the middle of a picture, so a function of ours does. */
void blastem_fatal_error(char* format, ...); /* (its name in this library: sega_names.h) */
int sega_test_armed;
static void gives_up(M68k* c)
{
    (void)c;
    if (sega_test_armed)
        blastem_fatal_error("made up by the test");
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
