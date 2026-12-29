/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The one thing a Master System, Game Gear or SG-1000 game's library exports, and what it answers. Included by the console's family
 * and by the library (sms_game.h). */
#ifndef RECOMPARCH_SMS_LIBRARY_H
#define RECOMPARCH_SMS_LIBRARY_H

#include "z80/z80_state.h"

/* One more whenever SmsCodeBus, Z80 or SmsBlock changes */
#define SMS_LIBRARY_ABI 1
#define SMS_LIBRARY_EXPORT "recomp_sms_game"

/* Compiled code that begins at `addr` while the cartridge's byte `place` stands there. The function was made from `size` bytes of
 * it from address `first` on; a cartridge's bytes don't change, so there is nothing to compare. */
typedef struct SmsBlock
{
    uint32_t addr, place;
    void (*run)(Z80*); /* goes on from pc, comes back with pc where it stopped */
    uint32_t first, size, crc;
} SmsBlock;

typedef struct SmsGame
{
    uint32_t abi, file_size, file_crc32; /* the game file it was made from */
    uint32_t count;
    const SmsBlock* blocks;
} SmsGame;

/* NULL if the library was made for another program version */
typedef const SmsGame* (*SmsGetGame)(uint32_t abi);

#endif
