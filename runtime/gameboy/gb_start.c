/* SPDX-License-Identifier: GPL-3.0-or-later */
/* gb_start.c: our own start-up program (gb_console.h gb_start_program).
 *
 * A game starts at 0100 and may rely on what the console left behind: the registers, the timer's
 * phase, where the picture is, which sound registers are set. Those values are publicly
 * documented (the community's Pan Docs, "Power-Up Sequence"); no console program was looked at to
 * write this. The timings are ours, chosen so the documented state is reached, and checked with
 * mooneye-test-suite's boot_* programs (MIT).
 *
 * The first sound channel must be left on, faded to silence. It is started here with the output
 * switched off, so nothing is heard. */
#include "gb_console.h"
#include <string.h>

typedef struct Out { uint8_t* p; unsigned n; } Out;
static void b1(Out* o, uint8_t a) { o->p[o->n++] = a; }
static void b2(Out* o, uint8_t a, uint8_t b) { b1(o, a); b1(o, b); }
static void b3(Out* o, uint8_t a, uint16_t v) { b1(o, a); b1(o, (uint8_t)v); b1(o, (uint8_t)(v >> 8)); }
static void io(Out* o, uint8_t reg, uint8_t v) { b2(o, 0x3E, v); b2(o, 0xE0, reg); }   /* ld a,v; ldh (reg),a */

/* Waits exactly `cycles` machine cycles (at least 20): bc counts down, then single steps */
static void wait_cycles(Out* o, unsigned cycles)
{
    const unsigned loops = (cycles - 2) / 7;   /* ld bc = 3, each turn 7, the last one 1 less */
    unsigned rest = cycles - (3 + loops * 7 - 1);
    b3(o, 0x01, (uint16_t)loops);
    b1(o, 0x0B);                               /* dec bc         */
    b1(o, 0x78);                               /* ld a,b         */
    b1(o, 0xB1);                               /* or c           */
    b2(o, 0x20, 0xFB);                         /* jr nz, dec bc  */
    while (rest--) b1(o, 0x00);
}

/* Machine cycles from the last timer reset to 0100 (what the timer's counter then shows, / 4): the
 * original and Pocket, a Color with a Color game, a Color with an original game.
 * And from switching the picture on to that reset: the game then starts in the last line of a
 * picture, with LY reading 0 (two pictures and a part; mooneye's boot_hwio passes from 6509 to
 * 6559, the documented STAT value holds from 6446 to 6556). */
enum { TIMER_DMG = 0xABCC / 4, TIMER_COLOR = 0x1EA0 / 4, TIMER_COLOR_ORIGINAL = 0x2678 / 4 };
enum { PICTURE_CYCLES = 17556 * 2 + 6532 };

unsigned gb_start_program(uint8_t* out, GbModel model, uint8_t flag)
{
    memset(out, 0, 0x900);
    Out o = { out, 0 };
    const int color = model == GB_CONSOLE_COLOR, color_game = color && flag & 0x80;
    const unsigned timer = color_game ? TIMER_COLOR : color ? TIMER_COLOR_ORIGINAL : TIMER_DMG;
    b3(&o, 0x31, 0xFFFE);                      /* ld sp,FFFE */
    b3(&o, 0x21, 0x8000);                      /* video memory cleared: ld hl,8000; xor a */
    b1(&o, 0xAF);
    b1(&o, 0x22);                              /* ld (hl+),a     */
    b2(&o, 0xCB, 0x6C);                        /* bit 5,h: A000? */
    b2(&o, 0x28, 0xFB);                        /* jr z           */
    io(&o, 0x26, 0x80);                        /* sound on, output off */
    io(&o, 0x25, 0x00);
    io(&o, 0x11, 0x80);
    io(&o, 0x12, 0xF3);
    io(&o, 0x13, 0xC1);
    io(&o, 0x14, 0x87);
    io(&o, 0x24, 0x77);
    io(&o, 0x47, 0xFC);
    if (color)
    {
        /* the cartridge's own flag decides between a Color game and an original one */
        io(&o, 0x48, 0x00);                    /* registers the Color leaves at other values (0xFF46:
                                                * gb_console.c; writing it here would start a copy that
                                                * takes the bus from this program) */
        io(&o, 0x49, 0x00);
        io(&o, 0x00, 0x30);
        io(&o, 0x4C, color_game ? flag : 0x04);
        io(&o, 0x6C, color_game ? 0xFE : 0xFF);
        io(&o, 0x68, 0x80);                    /* the background palettes white */
        b2(&o, 0x3E, 0xFF);
        b2(&o, 0x06, 64);
        b2(&o, 0xE0, 0x69);
        b1(&o, 0x05);
        b2(&o, 0x20, 0xFB);
        io(&o, 0x68, 0x88);                    /* where the palette indexes are left */
        io(&o, 0x6A, 0x90);
    }
    b2(&o, 0x16, 18);                          /* the channel fades out: 18 x 45000 cycles, 0.77 s */
    const unsigned again = o.n;
    wait_cycles(&o, 45000);
    b1(&o, 0x15);
    b2(&o, 0x20, (uint8_t)(again - (o.n + 2)));
    io(&o, 0x25, 0xF3);                        /* the output on: its small click dies away unheard */
    io(&o, 0x40, 0x91);                        /* the picture on */
    wait_cycles(&o, PICTURE_CYCLES + TIMER_DMG - timer);
    b2(&o, 0xE0, 0x04);                        /* the timer starts over */
    wait_cycles(&o, timer - 27);               /* what follows takes 27 machine cycles */
    if (color)
    {
        b3(&o, 0x01, 0x1180);                  /* af = 1180 */
        b1(&o, 0xC5);
        b1(&o, 0xF1);
        b3(&o, 0x01, 0x0000);                  /* bc, de, hl */
        b3(&o, 0x11, color_game ? 0xFF56 : 0x0008);
        b3(&o, 0x21, color_game ? 0x000D : 0x007C);
    }
    else
    {
        b3(&o, 0x01, model == GB_CONSOLE_POCKET ? 0xFFB0 : 0x01B0);
        b1(&o, 0xC5);
        b1(&o, 0xF1);
        b3(&o, 0x01, 0x0013);
        b3(&o, 0x11, 0x00D8);
        b3(&o, 0x21, 0x014D);
    }
    b3(&o, 0xC3, 0x00FE);
    out[0xFE] = 0xE0;                          /* ldh (50),a: the game's memory shows */
    out[0xFF] = 0x50;
    return o.n;
}
