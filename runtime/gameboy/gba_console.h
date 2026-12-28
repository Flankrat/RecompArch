/* SPDX-License-Identifier: GPL-3.0-or-later */
/* gba_console.h: one Game Boy Advance, run a picture at a time: mGBA's hardware with the game's compiled
 * code on it (gba_exec.h). It opens no file, window or device; what is saved goes in and out as bytes.
 *
 * No console file is needed or looked for: the system calls are answered by mGBA's own replacement for
 * the console's start-up program (MPL-2.0, part of mGBA), and a game starts at its first instruction.
 *
 * Several can exist side by side, each used by one thread at a time. Nothing here is shared with the
 * Game Boy Advance on a GameCube's cable (hw/gba_core.h). */
#ifndef RECOMP_GBA_CONSOLE_H
#define RECOMP_GBA_CONSOLE_H

#include "gba_abi.h"
#include "../retro/retro_code.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GBA_WIDTH 240
#define GBA_HEIGHT 160
#define GBA_LARGEST_ROM 0x02000000u     /* what the console can address: 32 MB */

/* The buttons, as the console numbers them */
enum
{
    GBA_PAD_A = 1 << 0, GBA_PAD_B = 1 << 1, GBA_PAD_SELECT = 1 << 2, GBA_PAD_START = 1 << 3,
    GBA_PAD_RIGHT = 1 << 4, GBA_PAD_LEFT = 1 << 5, GBA_PAD_UP = 1 << 6, GBA_PAD_DOWN = 1 << 7,
    GBA_PAD_R = 1 << 8, GBA_PAD_L = 1 << 9,
};

typedef struct GbaConsole GbaConsole;

/* rom must stay as it is until gba_console_free. code: the game's compiled code, NULL: interpreted.
 * NULL: *why says what is wrong with the file, in words for the player. Else *why is NULL, or says why
 * the code isn't used (it was made from another file, or by another version). */
GbaConsole* gba_console_new(const uint8_t* rom, size_t size, const GbaGame* code, const char** why);
void gba_console_free(GbaConsole* g);

/* Runs to the end of the next picture with these buttons held */
void gba_console_run(GbaConsole* g, unsigned pads);
/* The last picture: GBA_WIDTH x GBA_HEIGHT, 0xFFRRGGBB */
const uint32_t* gba_console_picture(const GbaConsole* g);
/* The sound since the last call: returns how many pairs (left, right), at gba_console_sound_rate() a second.
 * The game can change the rate (32768 to 262144); what was made before a change is brought to the new one. */
size_t gba_console_sound(GbaConsole* g, const int16_t** samples);
uint32_t gba_console_sound_rate(const GbaConsole* g);
double gba_console_rate(void);              /* pictures a second: 59.73 */
double gba_console_rumble(const GbaConsole* g);     /* 0..1: a cartridge with a motor, during the last picture */
/* The softer, darker colours of the console's own screen instead of the plain values */
void gba_console_screen_colors(GbaConsole* g, bool on);
void gba_console_reset(GbaConsole* g);      /* switched off and on; the cartridge keeps its save */

/* What the cartridge keeps, as a .sav file holds it: SRAM 32 KB, Flash 64 or 128 KB, EEPROM 512 bytes or
 * 8 KB, and 16 bytes more if it has a clock (mGBA's layout). Which one a cartridge has shows only when the
 * game first uses it. */
size_t gba_console_save_size(const GbaConsole* g);  /* 0: nothing is known to be kept (yet) */
size_t gba_console_save_read(GbaConsole* g, uint8_t* out, size_t size);
/* Before the first picture (it starts the console anew). A file cut short is filled up with FF, as empty memory reads. */
bool gba_console_save_write(GbaConsole* g, const uint8_t* data, size_t size);
/* Goes up when what is kept has changed. Finding out which kind of memory it is changes nothing. */
uint64_t gba_console_save_mark(GbaConsole* g);

RetroCounts gba_console_counts(const GbaConsole* g);
RetroCode* gba_console_code(GbaConsole* g);
/* A sum over all of the console's memory and registers, for tests that compare two runs */
uint64_t gba_console_state_sum(GbaConsole* g);

#ifdef __cplusplus
}
#endif
#endif
