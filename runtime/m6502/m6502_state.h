/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The registers of the 6502 in the NES (its chip is called 2A03 or 2A07 and has no decimal
 * arithmetic). Plain C, always handed over as a pointer.
 *
 * The flags lie apart, as they are used: n and z hold the last result (N is n's bit 7, Z is set
 * where z is 0), the others are 0 or 1. m6502_p() makes the byte a program sees. */
#ifndef RECOMPARCH_M6502_STATE_H
#define RECOMPARCH_M6502_STATE_H

#include <stdint.h>

enum
{
    M6502_IRQ = 1, /* somebody asks for an interrupt; stays while he asks    */
    M6502_NMI = 2  /* the NMI line went low; stays until the chip has seen to it */
};

typedef struct M6502
{
    uint8_t a, x, y, s;
    uint8_t n, z, v, c, d, i;
    uint16_t pc;
    uint8_t lines;        /* M6502_IRQ, M6502_NMI: the console sets and clears them at the end of a cycle */
    uint8_t sample;       /* what `lines` was when the present cycle began */
    uint8_t interrupt;    /* one follows this instruction */
    uint8_t jammed;       /* an opcode has stopped the chip: only a reset helps */
    uint8_t code_changed; /* set by the bus: compiled code must be looked up again (m6502_blocks.h) */
    uint64_t cycles, limit;
    void* user;           /* the console's */
    /* comparisons with MesenCE only: `cycles` at the last m6502_poll (m6502_ops.h, M6502_NMI_LIKE_MESENCE). Always here, used or
     * not, so that the struct is the same size in every part of a program (recompiled code may sit in a library of its own) */
    uint64_t polled_at;
} M6502;

#endif
