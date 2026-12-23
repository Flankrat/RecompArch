/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The smallest bus a Z80 can have: 64 KB of plain memory, ports that answer with a number made
 * from their address, and a list of every access with the moment it started. Also the example of
 * what a console has to provide. */
#ifndef RECOMPARCH_Z80_TEST_BUS_H
#define RECOMPARCH_Z80_TEST_BUS_H

#include "z80/z80_state.h"

typedef struct BusAccess
{
    uint64_t at; /* c->cycles when it started */
    uint16_t addr;
    uint8_t data;
    char kind; /* f opcode fetch, r w memory, i o ports */
} BusAccess;

typedef struct TestBus
{
    uint8_t mem[0x10000];
    BusAccess log[512];
    uint32_t count;
    uint32_t code_first, code_end; /* compiled code was made from what lies here */
    const uint8_t* port_data; /* what IN gets, one after the other; NULL: made from the address */
} TestBus;

static inline uint32_t tb_note(Z80* c, uint32_t a, uint32_t v, char kind)
{
    TestBus* b = (TestBus*)c->user;
    if (b->count < 512)
    {
        BusAccess* e = &b->log[b->count++];
        e->at = c->cycles;
        e->addr = (uint16_t)a;
        e->data = (uint8_t)v;
        e->kind = kind;
    }
    return v;
}
static inline void tb_wr(Z80* c, uint32_t a, uint32_t v)
{
    TestBus* b = (TestBus*)c->user;
    b->mem[a] = (uint8_t)v;
    if (a >= b->code_first && a < b->code_end)
        c->code_changed = 1; /* running compiled code leaves before its next instruction */
    tb_note(c, a, v, 'w');
}
static inline uint32_t tb_in(Z80* c, uint32_t port)
{
    TestBus* b = (TestBus*)c->user;
    return tb_note(c, port, b->port_data ? *b->port_data++ : (port * 0x9E37u >> 7) & 0xFF, 'i');
}

#define Z80_PEEK(c, a) (((TestBus*)(c)->user)->mem[(a) & 0xFFFF])
#define Z80_FETCH(c, a) tb_note(c, a, Z80_PEEK(c, a), 'f')
#define Z80_FETCH_TIME(c, a) ((void)Z80_FETCH(c, a))
#define Z80_RD(c, a) tb_note(c, a, Z80_PEEK(c, a), 'r')
#define Z80_RD_TIME(c, a) ((void)Z80_RD(c, a))
#define Z80_WR(c, a, v) tb_wr(c, a, v)
#define Z80_IN(c, port) tb_in(c, port)
#define Z80_OUT(c, port, v) ((void)tb_note(c, port, v, 'o'))
#define Z80_IDLE(c, n) ((void)(c), (void)(n))
#define Z80_INT_VECTOR(c) ((void)(c), 0xFFu)

#endif
