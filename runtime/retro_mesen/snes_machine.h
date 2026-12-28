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
    SNES_RUN_SOUND_LOST /* the sound program jumped into the middle of the sound chip's own start-up program, of which
                         * RecompArch only replaces what it does from its beginning (runtime/snes/snes_boot.c):
                         * snes_machine_words() is the sentence for the player */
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
/* The console's own 128 KB. After a real one's reset button they are as they were, and a few games look at them. */
uint8_t* snes_machine_ram(SnesMachine* m, uint32_t* size);

/* For tests: puts a program into the sound side's memory and starts it, without the conversation every game begins with. */
void snes_machine_load_sound(SnesMachine* m, uint16_t to, const uint8_t* bytes, uint32_t size, uint16_t entry);
uint8_t snes_machine_peek(SnesMachine* m, uint32_t address); /* a byte of the console's own 128 KB, 7E0000 to 7FFFFF */
uint64_t snes_machine_clock(const SnesMachine* m);

/* Compiled code, as tools/snes/recompile.py makes it: call before the first picture. Rows that don't fit this game are left
 * out; the answer is how many of the first table do fit. The sound side's are compared with its memory again
 * and again, because the game puts its sound programs there while it runs. The tables stay the caller's and have to
 * live as long as the console. */
struct W65816Block;
struct Spc700Block;
uint32_t snes_machine_use_code(SnesMachine* m, const struct W65816Block* code, uint32_t count, const struct Spc700Block* sound,
                               uint32_t sound_count);
/* How much ran where: functions entered, instructions interpreted. */
typedef struct SnesCounts
{
    uint64_t cpu_functions, cpu_interpreted, sound_functions, sound_interpreted;
} SnesCounts;
SnesCounts snes_machine_counts(const SnesMachine* m);
/* Where it ran without compiled code, for the next build (recompile.py --missed and --sound). For the sound side: places
 * that are new since the last call, and its 64 KB as they are now; ask after every picture. */
uint32_t snes_machine_missed(const SnesMachine* m, uint32_t* places, uint32_t most);
uint32_t snes_machine_sound_missed(SnesMachine* m, const uint8_t** memory, uint16_t* places, uint32_t most);

/* For tests (the Super FX's recompiled code against MesenCE's interpreter): called before and after each time the
 * memory manager lets a running Super FX catch up, with its state then. Nothing for cartridges without one. */
typedef struct SnesGsuSeen
{
    uint64_t cycles; /* MesenCE's CycleCount */
    uint16_t r[16];
    uint8_t z, c, s, ov, alt1, alt2, with, src, dst, buf, running;
} SnesGsuSeen;
void snes_machine_gsu_watch(SnesMachine* m, void (*seen)(void* user, const SnesGsuSeen* state), void* user);

enum
{
    SNES_B = 0x8000, SNES_Y = 0x4000, SNES_SELECT = 0x2000, SNES_START = 0x1000, SNES_UP = 0x0800, SNES_DOWN = 0x0400,
    SNES_LEFT = 0x0200, SNES_RIGHT = 0x0100, SNES_A = 0x0080, SNES_X = 0x0040, SNES_L = 0x0020, SNES_R = 0x0010
};

#ifdef __cplusplus
}
#endif
#endif
