/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The 68000's registers. Shared by every console that has one (Genesis: the main processor;
 * Saturn: the sound processor). Plain C: the player's game code library includes it too.
 *
 * The processor is always handed over as a pointer, never a global: two consoles can then run in
 * one process, and a whole processor can be copied for a save state.
 *
 * READ AHEAD. A 68000 fetches the next two words of the program before it needs them. While an
 * instruction starts, `ird` holds its opcode and `irc` the word after it. The order in which a
 * program's words are fetched shows on the bus (and so in the timing), which is why it is kept. */
#ifndef RECOMPARCH_M68K_STATE_H
#define RECOMPARCH_M68K_STATE_H

#include <stdint.h>

typedef struct M68k
{
    uint32_t d[8];
    uint32_t a[8];     /* a[7]: the stack pointer in use                                    */
    uint32_t other_sp; /* the stack pointer not in use: the user's in supervisor mode, or the
                        * supervisor's in user mode                                         */
    uint32_t pc;       /* the address of the instruction whose opcode is in ird             */
    uint16_t ird, irc; /* the two words read ahead                                          */

    /* The status register, taken apart: each flag is 0 or 1. */
    uint8_t x, n, z, v, c;
    uint8_t s, t;     /* supervisor mode, trace                                             */
    uint8_t ipl_mask; /* 0-7                                                                */

    uint8_t irq;     /* the interrupt level the console asks for (0: none); set by the bus  */
    uint8_t irq_nmi; /* level 7 is taken once per change to 7: 1 while one is waiting       */
    uint8_t stopped; /* STOP: waiting for an interrupt                                      */
    uint8_t halted;  /* a second fault while handling a fault: only a reset helps; pc, ird and
                      * irc mean nothing then                                               */

    uint8_t no_trace; /* the last instruction wasn't carried out (illegal, privileged, address error) */
    uint8_t code_changed; /* set by the bus (m68k_code_changed) when a write hits memory that compiled code was made
                           * from, or a bank is switched; compiled code then leaves before the next
                           * instruction (m68k_blocks.h). The interpreter doesn't look at it */

    uint64_t cycles; /* time, in the processor's own clock; right at every bus access       */
    uint64_t limit;  /* run until here                                                      */
    void* user;      /* the console's own                                                   */
} M68k;

/* For the bus: memory that compiled code was made from has changed. */
static inline void m68k_code_changed(M68k* c)
{
    if (!c->code_changed)
        c->code_changed = 1;
}

static inline uint16_t m68k_get_ccr(const M68k* c)
{
    return (uint16_t)(c->x << 4 | c->n << 3 | c->z << 2 | c->v << 1 | c->c);
}

static inline void m68k_set_ccr(M68k* c, uint32_t v)
{
    c->x = (v >> 4) & 1;
    c->n = (v >> 3) & 1;
    c->z = (v >> 2) & 1;
    c->v = (v >> 1) & 1;
    c->c = v & 1;
}

static inline uint16_t m68k_get_sr(const M68k* c)
{
    return (uint16_t)(c->t << 15 | c->s << 13 | c->ipl_mask << 8 | m68k_get_ccr(c));
}

/* Supervisor or user mode; the stack pointer changes with it. */
static inline void m68k_set_s(M68k* c, uint32_t s)
{
    if (c->s != s)
    {
        uint32_t sp = c->a[7];
        c->a[7] = c->other_sp;
        c->other_sp = sp;
        c->s = (uint8_t)s;
    }
}

/* For a bus that has to know when the program writes the status register (and so perhaps lets an
 * interrupt through): it may define this before including this file. */
#ifndef M68K_SR_WRITTEN
#define M68K_SR_WRITTEN(c) ((void)(c))
#endif

static inline void m68k_set_sr(M68k* c, uint32_t v)
{
    m68k_set_ccr(c, v);
    c->ipl_mask = (v >> 8) & 7;
    c->t = (v >> 15) & 1;
    m68k_set_s(c, (v >> 13) & 1);
    M68K_SR_WRITTEN(c);
}

#endif
