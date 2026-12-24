/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The registers of an NEC V30MZ (WonderSwan). Plain C: the player's game code library includes it too.
 *
 * It runs the 80186's instructions: 16-bit registers, addresses made of a segment and an offset. The
 * processor is always handed over as a pointer, never a global.
 *
 * What is kept between two instructions (the queue of fetched bytes, the state of a repeated instruction, the
 * overflow of the last multiplication) follows Core/WS/WsCpu.h and WsCpu.cpp of MesenCE
 * (https://github.com/nesdev-org/MesenCE, commit b21adf2), Copyright (C) 2014-2026 Sour, 2026 contributors,
 * GPL-3.0-or-later. */
#ifndef RECOMPARCH_V30MZ_STATE_H
#define RECOMPARCH_V30MZ_STATE_H

#include <stdint.h>

enum { V30_AX, V30_CX, V30_DX, V30_BX, V30_SP, V30_BP, V30_SI, V30_DI }; /* as instructions number them */
enum { V30_ES, V30_CS, V30_SS, V30_DS };

typedef struct V30
{
    uint16_t r[8], s[4], ip;
    uint8_t cf, pf, af, zf, sf, tf, intf, df, of, md; /* the flags, 0 or 1 each; md: bit 15 */
    uint8_t mul_of; /* what the last multiplication did to the overflow flag: divisions show it again */

    /* a repeated string instruction between two rounds: ip is at the instruction itself, behind its prefixes */
    uint8_t repeating;
    uint8_t rep;      /* 0 none, 1 REPNE, 2 REP / REPE */
    uint8_t over;     /* the segment prefix: 0 none, else the segment + 1 */
    uint16_t prefixes; /* how many prefix bytes there were */

    uint8_t irq;    /* the console asks for an interrupt */
    uint8_t halted; /* HLT: until it does */
    uint8_t code_changed; /* set to 1 by the bus when a write hits memory that compiled code was made from, or a bank is
                             switched */
    uint8_t color;  /* the chip of the Color and later: a multiplication leaves another zero flag */

    /* the bytes fetched ahead: how many (for the time it takes) and up to where. q_cs is the segment the program is
     * read from: that of the last jump, whatever MOV CS did since */
    uint8_t q_size, q_wait;
    uint16_t q_cs, q_ip;
    /* the fetched bytes themselves, each at the low 4 bits of its offset: the byte at ip is q_data[ip & 15]. A program
     * that writes over its own next bytes after they were fetched still runs the old ones, as the chip does */
    uint8_t q_data[16];

    uint64_t quiet_irq, quiet_trap; /* no interrupt / no trap at exactly this time (right after STI, MOV SS...) */
    uint64_t cycles;                /* time, in the processor's own clock (3.072 MHz) */
    uint64_t limit;                 /* run until here */
    void* user;                     /* the console's own */
} V30;

static inline uint32_t v30_get_flags(const V30* c)
{
    return 0x7002u | c->cf | (uint32_t)c->pf << 2 | (uint32_t)c->af << 4 | (uint32_t)c->zf << 6 | (uint32_t)c->sf << 7 | (uint32_t)c->tf << 8 |
           (uint32_t)c->intf << 9 | (uint32_t)c->df << 10 | (uint32_t)c->of << 11 | (uint32_t)c->md << 15;
}
static inline void v30_put_flags(V30* c, uint32_t v)
{
    c->cf = v & 1, c->pf = v >> 2 & 1, c->af = v >> 4 & 1, c->zf = v >> 6 & 1, c->sf = v >> 7 & 1, c->tf = v >> 8 & 1;
    c->intf = v >> 9 & 1, c->df = v >> 10 & 1, c->of = v >> 11 & 1, c->md = v >> 15 & 1;
}

#endif
