/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The Genesis / Mega Drive as a small set of functions: BlastEm's chips, RecompArch's processors
 * (sega_cpu.h takes a game's recompiled code). Plain C or C++, no window, no files, no real time.
 *
 * BlastEm keeps some of its state in global variables, so there is ONE console at a time. */
#ifndef RECOMPARCH_SEGA_CONSOLE_H
#define RECOMPARCH_SEGA_CONSOLE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A pad's buttons */
enum
{
    SEGA_UP = 1 << 0,
    SEGA_DOWN = 1 << 1,
    SEGA_LEFT = 1 << 2,
    SEGA_RIGHT = 1 << 3,
    SEGA_A = 1 << 4,
    SEGA_B = 1 << 5,
    SEGA_C = 1 << 6,
    SEGA_START = 1 << 7,
    SEGA_X = 1 << 8,
    SEGA_Y = 1 << 9,
    SEGA_Z = 1 << 10,
    SEGA_MODE = 1 << 11
};
#define SEGA_PADS 2

typedef struct SegaOptions
{
    char region;          /* 'U', 'J' or 'E' (50 Hz); 0: what the game asks for, the Americas first */
    uint8_t three_button; /* pads without X, Y, Z and Mode: a few early games dislike the others   */
} SegaOptions;

/* The game's file as it comes (.md, .bin, .gen: not the interleaved .smd). 0: why is in `error`. */
int sega_open(const uint8_t* rom, uint32_t size, const SegaOptions* options, char* error, size_t error_size);
void sega_close(void);
/* Until the next picture is finished. 0: the game did something this console can't go on from, and has
 * stopped (sega_hang_count has the words); only a saved state or opening it again helps then. */
int sega_run(const uint16_t pads[SEGA_PADS]);
/* The console's reset button; takes effect in the next picture. */
void sega_reset(void);

typedef struct SegaPicture
{
    const uint32_t* pixels; /* 0x00RRGGBB; valid until the next sega_run */
    uint32_t width, height; /* 320 or 256 wide, 224 or 240 high, twice that when interlaced */
    uint32_t pitch;         /* pixels from one row to the next */
    float aspect;           /* the shape on a television */
} SegaPicture;
SegaPicture sega_picture(void);
double sega_pictures_per_second(void);

/* What the last sega_run made: left and right in turn */
const int16_t* sega_sound(size_t* pairs);
double sega_sound_rate(void);

/* The whole console, in BlastEm's format (a few more bytes per processor) with checksums behind it. */
uint8_t* sega_save_state(size_t* size); /* free() it */
/* 0: damaged, another game's, another version's, or of a 50 Hz console for a 60 Hz one or the other way; the
 * running game isn't touched then. */
int sega_load_state(const uint8_t* state, size_t size);

/* The cartridge's own memory in the usual .srm layout; 0 bytes if it has none, or if the game's header
 * describes one that can't be. */
uint32_t sega_save_size(void);
void sega_save_read(uint8_t* out);
void sega_save_write(const uint8_t* in, uint32_t size);

/* The 64 KB of work RAM as 16-bit words, in the computer's byte order. */
uint16_t* sega_work_ram(void);
/* The Z80's 8 KB, where games put their sound programs */
const uint8_t* sega_sound_ram(void);
/* How often the game did something a real console hangs at; the last one in words. */
uint32_t sega_hang_count(const char** last);

#ifdef __cplusplus
}
#endif
#endif
