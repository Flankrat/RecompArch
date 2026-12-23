/* SPDX-License-Identifier: GPL-3.0-or-later */
/* gb_console.h: one Game Boy with a game in it, in plain C: SameBoy's hardware, the game's compiled
 * code, our own start-up program. No window, no sound device, no files: gb_family.cpp connects it
 * to the hub through runtime/retro. Several may exist at once. */
#ifndef RECOMP_GB_CONSOLE_H
#define RECOMP_GB_CONSOLE_H

#include "gbr_abi.h"
#include "../retro/retro_code.h"
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GbConsole GbConsole;

typedef enum GbModel
{
    GB_CONSOLE_AUTO,   /* Color for a cartridge that knows it, else the original */
    GB_CONSOLE_DMG,
    GB_CONSOLE_POCKET,
    GB_CONSOLE_COLOR
} GbModel;

enum { GB_WIDTH = 160, GB_HEIGHT = 144, GB_SOUND_RATE = 48000 };
/* gb_console_run's buttons */
enum { GB_PAD_RIGHT = 1, GB_PAD_LEFT = 2, GB_PAD_UP = 4, GB_PAD_DOWN = 8, GB_PAD_A = 16, GB_PAD_B = 32, GB_PAD_SELECT = 64, GB_PAD_START = 128 };

/* rom: the whole cartridge (copied). code: the game's compiled code, or NULL: everything is
 * interpreted. NULL on failure, *why then says what's wrong; *why may also be set on success
 * (the code doesn't fit and isn't used). */
GbConsole* gb_console_new(const uint8_t* rom, size_t size, const GbrGame* code, GbModel model, const char** why);
void gb_console_free(GbConsole* g);

/* Power off and on; cartridge memory stays */
void gb_console_reset(GbConsole* g);
/* Runs until a picture is finished (at most about a sixtieth of a second when it is off) */
void gb_console_run(GbConsole* g, unsigned buttons);
/* The last finished picture: GB_WIDTH x GB_HEIGHT, 0xAARRGGBB */
const uint32_t* gb_console_picture(const GbConsole* g);
/* The sound made since the last call: left and right, 16 bits. Returns the number of pairs. */
size_t gb_console_sound(GbConsole* g, const int16_t** samples);
/* How strongly the cartridge's motor turned during the last picture, 0..1 */
double gb_console_rumble(const GbConsole* g);
/* Pictures per second */
double gb_console_rate(const GbConsole* g);
int gb_console_is_color(const GbConsole* g);

/* The four colours of an original Game Boy's picture, light to dark (0xRRGGBB) */
void gb_console_colors(GbConsole* g, const uint32_t shades[4]);
/* Color games: how the real screen looked (1), or the plain values (0) */
void gb_console_screen_colors(GbConsole* g, int real);

/* The cartridge's battery-kept memory with its clock, as other emulators' .sav files hold them.
 * size 0: this cartridge keeps nothing. */
size_t gb_console_save_size(const GbConsole* g);
size_t gb_console_save_read(GbConsole* g, uint8_t* out, size_t size);
void gb_console_save_write(GbConsole* g, const uint8_t* data, size_t size);
/* A number that changes with the memory's contents (the clock's running time doesn't count) */
uint64_t gb_console_save_mark(const GbConsole* g);

RetroCounts gb_console_counts(const GbConsole* g);
RetroCode* gb_console_code(GbConsole* g);
/* Tests: a byte of memory as the program sees it, without side effects */
uint8_t gb_console_peek(GbConsole* g, uint16_t address);

/* The start-up program that takes the place of the console's own: written for RecompArch from
 * public descriptions of the state games find. It makes no picture and no sound. out: 0x900 bytes.
 * Returns how many of the 254 bytes there is room for it takes. */
unsigned gb_start_program(uint8_t* out, GbModel model, uint8_t cartridge_color_flag);

#ifdef __cplusplus
}
#endif
#endif
