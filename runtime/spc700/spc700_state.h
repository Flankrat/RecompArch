/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The registers of the SPC700, the processor of the SNES's sound side. Plain C, always handed
 * over as a pointer. The bits of PSW are kept apart, each 0 or 1; spc700_get_psw puts them together. */
#ifndef RECOMPARCH_SPC700_STATE_H
#define RECOMPARCH_SPC700_STATE_H

#include <stdint.h>

typedef struct Spc700
{
    uint8_t a, x, y, sp; /* the stack is always at 0100 + sp */
    uint16_t pc;
    uint16_t page; /* the direct page: 0000 or 0100 (the P bit) */
    uint8_t n, v, b, h, i, z, c;
    uint8_t stopped; /* SLEEP or STOP: nothing on a SNES wakes it but a reset */

    uint8_t code_changed; /* set to 1 by the bus when a write hits memory that compiled code was made from, or
                           * other memory shows up there; compiled code then leaves before the next
                           * instruction. The interpreter doesn't look at it */

    uint64_t cycles; /* time in the processor's own clock; right at every bus access */
    uint64_t limit;  /* run until here */
    void* user;      /* the console's own */
} Spc700;

#endif
