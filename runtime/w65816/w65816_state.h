/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The registers of the 65816, the main processor of the SNES (and of its cartridges' SA-1). Plain C,
 * always handed over as a pointer. The bits of the status register P are kept apart, each 0 or 1. */
#ifndef RECOMPARCH_W65816_STATE_H
#define RECOMPARCH_W65816_STATE_H

#include <stdint.h>

typedef struct W65816
{
    uint16_t a;       /* always all 16 bits; instructions on 8 bits leave the upper half alone */
    uint16_t x, y;    /* the upper half is 0 while x8 is set */
    uint16_t s, d;    /* stack pointer (in emulation 01xx) and direct page */
    uint16_t pc;
    uint8_t pb, db;   /* banks of the program and of data */
    uint8_t n, v, dec, i, z, c;
    uint8_t m8, x8;   /* M and X: A, or X and Y, are 8 bits wide */
    uint8_t e;        /* emulation of the 6502; m8 and x8 are 1 then */
    uint8_t waiting;  /* WAI: until an interrupt; 2: it has come, one cycle more */
    uint8_t stopped;  /* STP: until a reset */

    uint8_t irq_line;    /* 1 while the console asks for an interrupt (a level) */
    uint8_t nmi_pending; /* 1: an NMI has come and is waiting */
    uint8_t take;        /* an interrupt was seen in time: it comes before the next instruction. The processor
                          * looks once per instruction, before its last cycle (w65816_poll) */

    uint8_t code_changed; /* set to 1 by the bus when a write hits memory that compiled code was made from, or a
                           * bank is switched; compiled code then leaves before the next instruction. The
                           * interpreter doesn't look at it */

    uint64_t cycles; /* time in the unit the bus header chooses; right at every bus access */
    uint64_t limit;  /* run until here */
    void* user;      /* the console's own */
} W65816;

/* The state an instruction's meaning depends on, as in tools/w65816/isa.py: 0 to 3 native, + 2 for an
 * 8-bit A, + 1 for 8-bit X and Y; 7 emulation. */
#define W65816_MODE(c) ((uint32_t)((c)->e << 2 | (c)->m8 << 1 | (c)->x8))

#endif
