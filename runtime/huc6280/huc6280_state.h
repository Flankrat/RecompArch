/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The registers of the HuC6280, the TurboGrafx-16's processor. Plain C, always handed over as a pointer.
 *
 * The flags lie apart, as they are used: n and z hold the last result (N is n's bit 7, Z is set where z is 0), the
 * others are 0 or 1. huc6280_p() makes the byte a program sees. The memory map (MPR0 to MPR7) is the console's. */
#ifndef RECOMPARCH_HUC6280_STATE_H
#define RECOMPARCH_HUC6280_STATE_H

#include <stdint.h>

enum /* who asks for an interrupt */
{
    HUC6280_IRQ2 = 1, /* the CD unit; BRK leads to the same place */
    HUC6280_IRQ1 = 2, /* the picture chip */
    HUC6280_TIMER = 4
};

typedef struct Huc6280
{
    uint8_t a, x, y, s;
    uint8_t n, z, v, c, d, i, t;
    uint8_t interrupt;    /* set by the console in every cycle: who asks, 0 while c->i is set */
    uint8_t code_changed; /* set by the console: compiled code must be looked up again (huc6280_blocks.h) */
    uint16_t pc;
    uint64_t cycles, limit; /* cycles are counted by the console */
    void* user;             /* the console's */
} Huc6280;

#endif
