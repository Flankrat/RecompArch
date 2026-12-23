/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The Z80's registers. Shared by every console that has one (Genesis: the sound processor;
 * Master System and Game Gear: the main processor). Plain C, always handed over as a pointer.
 *
 * Besides the registers of the manual there are three a program can only see in odd places, but
 * some do: WZ, an address the chip notes for itself, shows in two flag bits after BIT; Q (did the
 * last instruction change the flags?) shows after SCF and CCF. */
#ifndef RECOMPARCH_Z80_STATE_H
#define RECOMPARCH_Z80_STATE_H

#include <stdint.h>

typedef struct Z80
{
    uint8_t a, f, b, c, d, e, h, l;
    uint8_t ixh, ixl, iyh, iyl;
    uint16_t sp, pc, wz;
    uint16_t af2, bc2, de2, hl2; /* the second set (EX AF,AF' and EXX) */
    uint8_t i, r;                /* r counts opcode fetches in its low 7 bits */
    uint8_t iff1, iff2, im;      /* interrupts allowed; the copy NMI keeps; mode 0-2 */
    uint8_t q;                   /* f if the last instruction wrote the flags, else 0 */
    uint8_t after_ei;            /* the last instruction was EI: no interrupt right after it */
    uint8_t after_ld_a_ir;       /* it was LD A,I or LD A,R: an interrupt now clears its P/V */
    uint8_t halted;              /* HALT: waiting for an interrupt; pc is behind the HALT */

    uint8_t code_changed; /* set to 1 by the bus when a write hits memory that compiled code was made from, or a
                           * bank is switched; compiled code then leaves before the next instruction. The
                           * interpreter doesn't look at it */

    uint8_t int_line;    /* 1 while the console asks for an interrupt (a level) */
    uint8_t nmi_pending; /* 1: an NMI has come and is waiting */

    uint64_t cycles; /* time in the processor's own clock; right at every bus access */
    uint64_t limit;  /* run until here */
    void* user;      /* the console's own */
} Z80;

/* The flags in f */
enum
{
    Z80_C = 0x01,
    Z80_N = 0x02,
    Z80_P = 0x04, /* parity or overflow */
    Z80_X = 0x08, /* a copy of bit 3 of some result */
    Z80_H = 0x10,
    Z80_Y = 0x20, /* a copy of bit 5 */
    Z80_Z = 0x40,
    Z80_S = 0x80
};

#endif
