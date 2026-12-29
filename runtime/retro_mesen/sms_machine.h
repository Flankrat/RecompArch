/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A whole Master System, Game Gear or SG-1000: MesenCE's picture chip, sound chip, memory map and cartridge boards with RecompArch's
 * Z80, compiled or interpreted. One call runs one picture; nothing in it asks what time it is on the PC.
 * No file from a console is needed: games start as they do behind the start-up program. */
#ifndef RECOMPARCH_SMS_MACHINE_H
#define RECOMPARCH_SMS_MACHINE_H

#include <stddef.h>
#include <stdint.h>
#include "sms_cart.h"
#include "sms_library.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct SmsMachine SmsMachine;

enum
{
    SMS_KEPT_SIZE = 0x8000, /* the largest memory with a battery in a cartridge */
    SMS_WIDTH = 256,
    SMS_LINES = 240,
    SMS_SOUND_RATE = 96000
};

typedef struct SmsOptions /* the first two count when the console is made, the others from the next picture on */
{
    int pal;      /* Master System: 50 pictures a second */
    int japan;    /* Game Gear: it says that it is a Japanese one */
    int sprites;  /* no limit of sprites in a line */
    int sms_colours; /* SG-1000: in the colours a Master System shows */
} SmsOptions;

/* cart: stays the caller's. console: SMS_MASTER_SYSTEM... kept: what sms_machine_kept gave when the game was played before, or
 * NULL. NULL: out of memory. */
SmsMachine* sms_machine_new(const SmsFile* cart, int console, const SmsOptions* options, const uint8_t* kept, uint32_t kept_size);
void sms_machine_free(SmsMachine* m);
void sms_machine_options(SmsMachine* m, const SmsOptions* options);

/* Recompiled code: the table of recompile.py and how many rows it has (one without a function is left out).
 * It has to stay where it is. Returns how many places have code now. */
size_t sms_machine_code(SmsMachine* m, const SmsBlock* blocks, size_t count);

enum
{
    SMS_UP = 0x01, SMS_DOWN = 0x02, SMS_LEFT = 0x04, SMS_RIGHT = 0x08, SMS_1 = 0x10, SMS_2 = 0x20,
    SMS_PAUSE = 0x40 /* the button on the console; the Game Gear's Start. Either pad's */
};
/* Runs until the next picture is finished, with these buttons held. The Game Gear has the first pad alone. */
void sms_machine_frame(SmsMachine* m, uint8_t pad1, uint8_t pad2);

typedef struct SmsPicture
{
    uint32_t width, height;
    float aspect;
} SmsPicture;
/* The finished picture, 0xFFRRGGBB in `out` (at most SMS_WIDTH x SMS_LINES): 256 x 192, 224 or 240, the Game Gear's 160 x 144. */
SmsPicture sms_machine_picture(const SmsMachine* m, uint32_t* out);
/* The sound made since the picture before, left and right in turn, SMS_SOUND_RATE pairs a second. */
const int16_t* sms_machine_sound(const SmsMachine* m, uint32_t* pairs);
double sms_machine_rate(const SmsMachine* m); /* pictures a second */

/* The SMS_KEPT_SIZE bytes of the cartridge's own memory as they are now; valid until the machine goes. *used: how many of them the
 * game keeps (0, 8 KB, 16 KB or 32 KB): what it has changed, and at least as much as it was given. NULL and 0: there is none. */
const uint8_t* sms_machine_kept(const SmsMachine* m, uint32_t* used);

/* How much of the time ran compiled, and the places without compiled code that were reached: "place address" lines for
 * recompile.py --missed. The list's leading whole lines that fit are written to `text` (at most `size` bytes with the
 * ending 0, always written when size > 0; text may be NULL with size 0); returns its full length. */
typedef struct SmsMachineTime /* in the processor's cycles */
{
    uint64_t all, compiled, in_ram;  /* in_ram: interpreted, because the code lies in memory */
    uint64_t waiting;                /* halted until the next interrupt, and interrupts being taken: nobody's code */
    uint64_t entries, own_bank;      /* times compiled code was entered; and switched away the bank it ran in */
} SmsMachineTime;
void sms_machine_time(const SmsMachine* m, SmsMachineTime* time);
size_t sms_machine_missed(const SmsMachine* m, char* text, size_t size);

/* For tests: every access of the processor (what: 0 a read, 1 a write, 2 a port read, 3 a port written), and its memory. */
typedef void (*SmsWatch)(void* user, uint64_t cycle, uint16_t addr, uint8_t value, int what);
void sms_machine_watch(SmsMachine* m, SmsWatch watch, void* user);
const uint8_t* sms_machine_memory(SmsMachine* m, uint32_t* size); /* 8 KB, from C000 on */
const Z80* sms_machine_processor(const SmsMachine* m);

#ifdef __cplusplus
}
#endif
#endif
