/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A whole SNES: MesenCE's picture chip, memory transfers, timers and sound chip with RecompArch's 65816 and SPC700.
 * One call runs one picture; nothing in it asks what time it is on the PC. */
#ifndef RECOMPARCH_SNES_MACHINE_H
#define RECOMPARCH_SNES_MACHINE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct SnesMachine SnesMachine;

/* NULL: *why says, in a sentence for the player, what is wrong with this file. */
SnesMachine* snes_machine_new(const uint8_t* file, size_t length, const char** why);
void snes_machine_free(SnesMachine* m);

typedef enum SnesRun
{
    SNES_RUN_OK,
    SNES_RUN_NO_SOUND_START /* the game waits for the sound chip's own start-up program, for which RecompArch has no
                             * replacement yet: snes_machine_words() is the sentence for the player */
} SnesRun;

/* Runs until the next picture is finished. pads: the buttons of two pads, SNES_* below. */
SnesRun snes_machine_frame(SnesMachine* m, const uint16_t pads[2]);
const char* snes_machine_words(SnesRun result);

/* The picture: 256x239 or 512x478, 15 bits per point, red lowest. */
const uint16_t* snes_machine_picture(const SnesMachine* m, uint32_t* width, uint32_t* height);
/* The sound made since the picture before: `*frames` pairs, left and right, 32,000 a second. */
const int16_t* snes_machine_sound(const SnesMachine* m, uint32_t* frames);
/* The cartridge's RAM (a save, if there is a battery). */
uint8_t* snes_machine_save(SnesMachine* m, uint32_t* size);

/* For tests, until the start-up program has a replacement: puts a program into the sound side's memory and starts it. */
void snes_machine_load_sound(SnesMachine* m, uint16_t to, const uint8_t* bytes, uint32_t size, uint16_t entry);
uint8_t snes_machine_peek(SnesMachine* m, uint32_t address); /* a byte of the console's own 128 KB, 7E0000 to 7FFFFF */
uint64_t snes_machine_clock(const SnesMachine* m);
uint64_t snes_machine_ports_early(const SnesMachine* m); /* see Spc::Run in snes_machine.cpp */

enum
{
    SNES_B = 0x8000, SNES_Y = 0x4000, SNES_SELECT = 0x2000, SNES_START = 0x1000, SNES_UP = 0x0800, SNES_DOWN = 0x0400,
    SNES_LEFT = 0x0200, SNES_RIGHT = 0x0100, SNES_A = 0x0080, SNES_X = 0x0040, SNES_L = 0x0020, SNES_R = 0x0010
};

#ifdef __cplusplus
}
#endif
#endif
