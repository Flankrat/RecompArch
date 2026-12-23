/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * RecompArch: the SNES sound processor's power-on conversation with the game,
 * as native C. Written from a description of the conversation only.
 */
#ifndef SNES_BOOT_H
#define SNES_BOOT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Sound processor cycles charged per look. A byte takes at least two looks;
 * the published best case is about 25 cycles per byte. */
#define SNES_BOOT_LOOK_CYCLES 12u

/* What the conversation works on. No field may be NULL, except user. */
typedef struct SnesBootMachine {
    uint8_t *incoming; /* the 4 ports as the main side wrote them; the live
                        * ones, not a copy, because they get cleared */
    uint8_t *outgoing; /* the 4 ports as the main side will read them */
    uint8_t *ram;      /* the sound processor's 64 KB */
    /* An uploaded byte for 00F0 to 00FF: do what a store by the sound
     * processor does there. Such bytes are not put in ram by this unit. */
    void (*store_register)(void *user, uint16_t address, uint8_t value);
    void *user;
} SnesBootMachine;

typedef enum SnesBootReason {
    SNES_BOOT_RESET, /* power-on or console reset */
    SNES_BOOT_RETURN /* a sound program jumped back to FFC0 for a new upload */
} SnesBootReason;

/* The processor's registers when the game's sound program starts. */
typedef struct SnesBootStart {
    uint16_t pc;
    uint8_t a, x, y, sp, flags;
} SnesBootStart;

/* Plain data without pointers: may be copied for save states. The machine
 * saves its ports and RAM itself. */
typedef struct SnesBoot {
    /* For the machine to read. Set to 0 by a reset, kept by a return. */
    uint32_t zero_requests; /* requests numbered 0: if one opened a block, its
                             * first byte could not be told apart */
    uint32_t control_bytes; /* bytes uploaded to 00F0 and 00F1 */

    /* These belong to snes_boot.c. */
    uint16_t address;   /* where the next byte goes, or the start address */
    uint8_t phase;      /* greeting, loading or launched */
    uint8_t answered;   /* last number repeated to the main side */
    uint8_t idle;       /* the value of port 0 that means: nothing new */
    uint8_t block_used; /* the open block has had at least one byte */
    uint8_t have_seen;  /* seen[] holds the previous look */
    uint8_t seen[4];    /* the ports as the previous look found them */
} SnesBoot;

/* The sound processor has arrived at its power-on program (FFC0). Clears the
 * incoming ports and RAM 0000 to 00EF, then shows the greeting. A reset also
 * sets outgoing ports 2 and 3 to 0. At a reset the machine itself must have
 * the chip's program switched on and the timers off. */
void snes_boot_begin(SnesBoot *boot, const SnesBootMachine *machine,
                     SnesBootReason reason);

/* One look at the ports. cost receives the cycles it took; call again when
 * they have passed. Returns -1 to go on waiting; otherwise the address (0 to
 * 65535) at which the game's sound program starts, with *start filled in: the
 * machine must load all of it into the processor. After begin, port 0 is the
 * only outgoing port this writes. */
int snes_boot_step(SnesBoot *boot, const SnesBootMachine *machine,
                   SnesBootStart *start, unsigned *cost);

#ifdef __cplusplus
}
#endif

#endif
