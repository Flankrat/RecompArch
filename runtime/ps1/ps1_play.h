/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ps1_play.h: a program (PS-X EXE) from its bytes to running, for whoever shows it: the hub's family, a test. One at a time.
 * Pictures, sound, controllers and cards: ps1_machine.h. */
#ifndef RECOMPARCH_PS1_PLAY_H
#define RECOMPARCH_PS1_PLAY_H

#include <stdint.h>

/* What a game's library hands over (its export PS1_LIBRARY_EXPORT returns it): the pieces of compiled code */
#define PS1_LIBRARY_EXPORT "recomp_ps1_game"
#define PS1_LIBRARY_ABI 2u /* (2: MipsState grew by `over`) */
typedef struct Ps1Library { uint32_t abi, count; const struct MipsPiece* const* pieces; } Ps1Library;
typedef const Ps1Library* (*Ps1GetLibrary)(uint32_t abi);

int ps1_play_is_program(const uint8_t* file, uint32_t size);
int ps1_play_is_european(const uint8_t* file, uint32_t size); /* what its header says */
/* library: NULL runs it interpreted. NULL, or why it can't start (words for the player) */
const char* ps1_play_open(const uint8_t* file, uint32_t size, const Ps1Library* library, int pal, void (*text)(char));
/* The same for a disc: `file` is the program it starts, `stack` what its SYSTEM.CNF says (0: nothing). The program begins once the
 * drive has come up to speed, about a second, as after a console's logo. `disc` stays until ps1_play_close or another is put in */
struct Ps1DiscReader; /* (ps1_machine.h; a game's library includes this file without that one) */
const char* ps1_play_open_disc(const struct Ps1DiscReader* disc, const char* region, uint32_t stack, const uint8_t* file, uint32_t size,
                               const Ps1Library* library, int pal, void (*text)(char));
/* A disc with the player's own BIOS (512 KB), as a console does it: the processor starts in the BIOS, which gets the drive going, reads
 * the disc's program and starts it. All of the BIOS is interpreted. The game's compiled code runs as without one: a piece of it is only
 * used while memory holds the very bytes it was made from, whoever has put them there. ps1_system.c isn't used at all */
const char* ps1_play_open_bios(const struct Ps1DiscReader* disc, const char* region, const uint8_t* bios, const Ps1Library* library, int pal);
/* for the log, between two frames: where the processor is, its status register, the interrupts asked for << 16 | wanted */
void ps1_play_where(uint32_t* pc, uint32_t* status, uint32_t* interrupts);
/* for the log: the calls the program has made to the console's system that ours doesn't have (table 0-2: A, B, C), in the order in which they
 * were first made, with what it handed over then; `times`: how often so far. NULL: no more, or the player's own BIOS runs */
typedef struct Ps1UnknownCall { uint32_t table, n, a[4], from, times; } Ps1UnknownCall;
const Ps1UnknownCall* ps1_play_unknown_call(unsigned i);
int ps1_play_stopped(uint32_t* pc); /* 1: the program did something it can't go on from (or a break), and where */
void ps1_play_counts(uint64_t* compiled_cycles, uint64_t* interpreted);
void ps1_play_close(void);

#endif
