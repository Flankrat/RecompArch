/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A whole NES: MesenCE's picture chip, sound chip and cartridge boards with RecompArch's 6502, compiled or interpreted.
 * One call runs one picture; nothing in it asks what time it is on the PC. It needs no file from a console. */
#ifndef RECOMPARCH_NES_MACHINE_H
#define RECOMPARCH_NES_MACHINE_H

#include <stddef.h>
#include <stdint.h>
#include "nes_code.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct NesMachine NesMachine;

/* Memory a battery keeps. Most cartridges have one, called ".sav"; some have several.
 * Boards 111 and 30 (this one with the battery's mark) have none: the game writes into its own program chip. What is kept of them is one
 * part, NES_KEPT_FLASH, of changing size: the list of what differs from the file, as an IPS patch ("PATCHEOF" when nothing does). */
#define NES_KEPT_FLASH ".ips"
typedef struct NesKept
{
    const char* name;
    const uint8_t* bytes;
    uint32_t size;
} NesKept;

/* kept: what nes_machine_kept gave when the game was played before, `parts` of them.
 * A NES_KEPT_FLASH that isn't whole, or reaches outside the chip, is left out: the game begins without it.
 * NULL: *why says, in a sentence for the player, what is wrong with this file. */
NesMachine* nes_machine_new(const uint8_t* file, size_t length, const NesKept* kept, uint32_t parts, const char** why);
void nes_machine_free(NesMachine* m);

/* Recompiled code: the table of recompile.py and how many rows it has (one without a function is left out).
 * It has to stay where it is. */
size_t nes_machine_code(NesMachine* m, const struct M6502Block* blocks, size_t count); /* returns how many places have code now */

/* Runs until the next picture is finished. pads: the buttons of two pads, NES_* below. */
void nes_machine_frame(NesMachine* m, const uint8_t pads[2]);
void nes_machine_reset(NesMachine* m); /* the button on the console */

/* The picture: 256x240 colour numbers of the chip, 0 to 511; nes_machine_colours makes red, green, blue of them. */
const uint16_t* nes_machine_picture(const NesMachine* m);
void nes_machine_colours(uint32_t rgb[512]); /* 0xRRGGBB */
/* The sound made since the picture before, one channel, NES_SOUND_RATE a second. */
const int16_t* nes_machine_sound(const NesMachine* m, uint32_t* count);
uint32_t nes_machine_rate(const NesMachine* m); /* pictures in 1000 seconds */

/* Part number `part` of what the battery keeps, as it is now; 0 behind the last one. Valid until the next call. */
int nes_machine_kept(NesMachine* m, uint32_t part, NesKept* kept);

/* How much of the time ran compiled, and the places without compiled code that were reached: "place address" lines
 * for recompile.py --missed. The list's leading whole lines that fit are written to `text` (at most `size` bytes with the
 * ending 0, always written when size > 0; text may be NULL with size 0); returns its full length. */
void nes_machine_time(const NesMachine* m, NesMachineTime* time);
size_t nes_machine_missed(const NesMachine* m, char* text, size_t size);

/* For tests: every access of the processor, and a byte of the console's own 2 KB. */
void nes_machine_watch(NesMachine* m, void (*watch)(void* user, uint64_t cycle, uint16_t addr, uint8_t value, int write), void* user);
uint8_t nes_machine_peek(NesMachine* m, uint32_t address);

enum
{
    NES_A = 0x01, NES_B = 0x02, NES_SELECT = 0x04, NES_START = 0x08, NES_UP = 0x10, NES_DOWN = 0x20, NES_LEFT = 0x40, NES_RIGHT = 0x80
};
#ifndef NES_SOUND_RATE
#define NES_SOUND_RATE 48000
#endif

#ifdef __cplusplus
}
#endif
#endif
