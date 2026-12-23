/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What recompiled 68000 code (tools/m68k/emit_blocks.py) needs besides m68k_ops.h. */
#ifndef RECOMPARCH_M68K_BLOCKS_H
#define RECOMPARCH_M68K_BLOCKS_H

#include "m68k_ops.h"

typedef struct M68kBlock
{
    uint32_t addr;     /* where execution may enter                               */
    void (*run)(M68k*); /* goes on from c->pc, comes back with c->pc where it stopped */
    uint32_t first, size, crc; /* the program bytes it was made from               */
} M68kBlock;

/* Notes where the code stopped: the next instruction and the two words read ahead. */
#define M68K_HERE(at, w0, w1) (c->pc = (at), c->ird = (uint16_t)(w0), c->irc = (uint16_t)(w1))

/* One more instruction is carried out by compiled code: a console that counts them defines this. */
#ifndef M68K_RAN
#define M68K_RAN(c) ((void)0)
#endif

/* Before every instruction: leave when the time is up, an interrupt is to be taken, the program
 * traces itself, or the bus has noticed a change to compiled code (code_changed). The dispatcher
 * outside sees to it; after code_changed it sets that back to 0 and checks the CRCs of the
 * functions concerned before it enters one again. */
#define M68K_CHECK(at, w0, w1)                                                                               \
    if (c->cycles >= c->limit || m68k_irq_ready(c) || c->t || c->code_changed)                               \
    {                                                                                                        \
        m68k_leave(c, at, w0, w1);                                                                           \
        return;                                                                                              \
    }                                                                                                        \
    M68K_RAN(c);

/* A program word whose time has been charged already: read without a bus access. */
#ifndef M68K_IFETCH_WORD
#define M68K_IFETCH_WORD(c, addr) M68K_IFETCH(c, addr)
#endif

/* THE WORDS READ AHEAD WHEN CODE CHANGES. A real 68000 goes on with the two words it has read, even if
 * they are changed in memory afterwards. So in an instruction that has written to memory, program
 * words read after code_changed was set are taken from memory then and there, into irc and ird;
 * code_changed counts them (1: none yet, 2: one, 3: two or more). Words read before the change are
 * those the function was made from. */
static inline void m68k_keep_word(M68k* c, uint32_t w)
{
    c->ird = c->irc;
    c->irc = (uint16_t)w;
    if (c->code_changed < 3)
        c->code_changed++;
}
static inline void m68k_fetch_time_after_write(M68k* c, uint32_t a)
{
    if (c->code_changed)
        m68k_keep_word(c, M68K_IFETCH_WORD(c, M68K_BUS(a)));
    m68k_fetch_time(c, a);
}
static inline void m68k_leave(M68k* c, uint32_t at, uint32_t w0, uint32_t w1)
{
    c->pc = at;
    if (c->code_changed < 3)
        c->ird = (uint16_t)w0;
    if (c->code_changed < 2)
        c->irc = (uint16_t)w1;
}

/* The last instruction of a function: the word two ahead belongs to code the function doesn't have,
 * so it is really read (at `a`), at its time. */
static inline void m68k_fetch_behind(M68k* c, uint32_t a)
{
    const uint32_t w = m68k_fetch(c, a);
    if (c->code_changed)
        m68k_keep_word(c, w);
    else
        c->irc = (uint16_t)w;
}
static inline void m68k_end_of_code(M68k* c, uint32_t at, uint32_t w0)
{
    c->pc = at;
    if (c->code_changed < 3)
        c->ird = (uint16_t)w0;
}

#endif
