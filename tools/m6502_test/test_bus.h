/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The smallest bus a 6502 can have: 64 KB of plain memory, interrupt lines that change at moments
 * set beforehand, and a list of every access with the moment it started. Also the example of what a
 * console has to provide. */
#ifndef RECOMPARCH_M6502_TEST_BUS_H
#define RECOMPARCH_M6502_TEST_BUS_H

#include "m6502/m6502_state.h"

typedef struct BusAccess
{
    uint64_t at; /* c->cycles when it started */
    uint16_t addr;
    uint8_t data;
    char kind; /* r w, s: the processor waits */
} BusAccess;

typedef struct TestBus
{
    uint8_t mem[0x10000];
    BusAccess log[1024];
    uint32_t count;
    uint32_t code_first, code_end; /* compiled code was made from what lies here */
    uint64_t irq_from, irq_to;     /* somebody asks for an interrupt at the end of these cycles... */
    uint64_t nmi_at;               /* ...and the NMI line goes low at the end of this one */
    uint64_t stop_at;              /* a read that would start now has to wait for STOP cycles */
} TestBus;

#define TB_STOP 3

/* The end of a cycle: what the interrupt lines are now. */
static inline uint32_t tb_cycle(M6502* c, uint32_t a, uint32_t v, char kind)
{
    TestBus* b = (TestBus*)c->user;
    if (b->count < 1024)
    {
        BusAccess* e = &b->log[b->count++];
        e->at = c->cycles;
        e->addr = (uint16_t)a;
        e->data = (uint8_t)v;
        e->kind = kind;
    }
    c->lines &= (uint8_t)~M6502_IRQ;
    if (c->cycles >= b->irq_from && c->cycles < b->irq_to)
        c->lines |= M6502_IRQ;
    if (c->cycles == b->nmi_at)
        c->lines |= M6502_NMI;
    return v;
}
/* Before a read: the cycles a console may put in, as the NES does for its memory copies. */
static inline void tb_wait(M6502* c, uint32_t a)
{
    TestBus* b = (TestBus*)c->user;
    int k;
    if (c->cycles != b->stop_at)
        return;
    b->stop_at = ~(uint64_t)0;
    for (k = 0; k < TB_STOP; k++)
    {
        tb_cycle(c, a, 0, 's');
        c->cycles++;
    }
    c->sample = c->lines; /* m6502_cycle_begins */
}
static inline uint32_t tb_rd(M6502* c, uint32_t a)
{
    tb_wait(c, a);
    return tb_cycle(c, a, ((TestBus*)c->user)->mem[a], 'r');
}
static inline void tb_known(M6502* c, uint32_t a, uint32_t v)
{
    tb_wait(c, a);
    tb_cycle(c, a, v, 'r');
}
static inline void tb_wr(M6502* c, uint32_t a, uint32_t v)
{
    TestBus* b = (TestBus*)c->user;
    b->mem[a] = (uint8_t)v;
    if (a >= b->code_first && a < b->code_end)
        c->code_changed = 1; /* running compiled code leaves before its next instruction */
    tb_cycle(c, a, v, 'w');
}

#define M6502_RD(c, a) tb_rd(c, a)
#define M6502_KNOWN(c, a, v) tb_known(c, a, v)
#define M6502_WR(c, a, v) tb_wr(c, a, v)

#endif
