/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A whole WonderSwan (Color): MesenCE's picture chip, sound chip, timers, copies and cartridges with RecompArch's V30MZ. One
 * call runs one picture. It needs no file from a console: it starts as the console is when its start-up program has
 * finished. A cartridge with a clock reads the PC's; nothing else does. */
#ifndef RECOMPARCH_WS_MACHINE_H
#define RECOMPARCH_WS_MACHINE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct WsMachine WsMachine;

/* What is kept while the console is off: ".sav" and ".eeprom" in the cartridge, ".ieeprom" in the console (the player's name
 * and so on; the same for all games), ".rtc" the cartridge's clock. */
typedef struct WsKept
{
    const char* name;
    const uint8_t* bytes;
    uint32_t size;
} WsKept;

enum { WS_COLOR, WS_MONO }; /* which console: a Color plays both kinds of games, the first WonderSwan only those without colours */

/* kept: what ws_machine_kept gave before. A game made for the Color alone gets one whatever `model` says.
 * NULL: *why says, for the player, what is wrong with this file. */
WsMachine* ws_machine_new(const uint8_t* file, size_t length, const WsKept* kept, uint32_t parts, int model, const char** why);
void ws_machine_free(WsMachine* m);
void ws_machine_frame(WsMachine* m, uint16_t held); /* until the next picture is finished; held: WS_* below */

/* The picture: 224x144 points, 0RGB with four bits each. upright: the game wants the console held with its long side up. */
const uint16_t* ws_machine_picture(const WsMachine* m);
int ws_machine_upright(const WsMachine* m);
int ws_machine_in_colour(const WsMachine* m); /* 0: the picture is made of 16 greys now */
/* The sound made meanwhile, left and right in turn, WS_SOUND_RATE a second. */
const int16_t* ws_machine_sound(const WsMachine* m, uint32_t* pairs);
int ws_machine_kept(WsMachine* m, uint32_t part, WsKept* kept);

/* The game's recompiled code (ws_code.h); the table stays the caller's. count 0: interpreted. How many of them can be entered. */
struct V30Block;
uint32_t ws_machine_code(WsMachine* m, const struct V30Block* blocks, uint32_t count);
/* Called for each jump to a place in the cartridge without recompiled code: place in the file (ws_code_size), offset */
void ws_machine_on_missed(WsMachine* m, void (*missed)(void* user, uint32_t place, uint16_t ip), void* user);
typedef struct WsMachineTime /* in the processor's clocks, 3,072,000 a second */
{
    uint64_t all, compiled, asleep;
    uint64_t in_ram, missed; /* interpreted: the code lies in memory; it isn't recompiled */
    /* the rest is interpreted too, whatever is recompiled: from where an interrupt came back to, and the later rounds of a
     * repeated instruction, up to the next place where recompiled code can be entered */
    uint64_t entries;                       /* times recompiled code was entered */
} WsMachineTime;
void ws_machine_time(const WsMachine* m, WsMachineTime* t);

uint8_t ws_machine_peek(WsMachine* m, uint32_t address); /* for tests: the console's own memory */

enum /* as port B5 gives them: the four lower ones, the four on the left, the rest */
{
    WS_Y1 = 0x001, WS_Y2 = 0x002, WS_Y3 = 0x004, WS_Y4 = 0x008, WS_X1 = 0x010, WS_X2 = 0x020, WS_X3 = 0x040, WS_X4 = 0x080,
    WS_START = 0x200, WS_A = 0x400, WS_B = 0x800
};
#define WS_SOUND_RATE 24000
#define WS_PICTURES 75472 /* in 1000 seconds: 3,072,000 / (256 * 159) */

#ifdef __cplusplus
}
#endif
#endif
