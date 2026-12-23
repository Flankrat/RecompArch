/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The smallest bus a V810 can have: 16 MB of plain memory that repeats through all 4 GB, and a
 * list of every data access with the moment it started. The test uses it; it is also the example of
 * what a console has to provide. */
#ifndef RECOMPARCH_V810_TEST_BUS_H
#define RECOMPARCH_V810_TEST_BUS_H

#include <string.h>

#include "v810/v810_state.h"

typedef struct BusAccess
{
    uint64_t at; /* c->cycles when it started */
    uint32_t addr, data;
    uint8_t write, bytes;
} BusAccess;

typedef struct TestBus
{
    uint8_t* mem; /* 16 MB, low byte first (this file is for little-endian PCs) */
    BusAccess log[4096];
    uint32_t count;
    uint32_t code_first, code_end; /* compiled code was made from what lies here (places in mem) */
} TestBus;

static inline void tb_note(V810* c, uint32_t a, uint32_t v, int write, int bytes)
{
    TestBus* b = (TestBus*)c->user;
    if (b->count < 4096)
    {
        BusAccess* e = &b->log[b->count++];
        e->at = c->cycles;
        e->addr = a;
        e->data = v;
        e->write = (uint8_t)write;
        e->bytes = (uint8_t)bytes;
    }
}
static inline uint32_t tb_read(V810* c, uint32_t a, int bytes)
{
    uint32_t v = 0;
    memcpy(&v, ((TestBus*)c->user)->mem + (a & 0xFFFFFF), (size_t)bytes);
    tb_note(c, a, v, 0, bytes);
    return v;
}
static inline void tb_write(V810* c, uint32_t a, uint32_t v, int bytes)
{
    TestBus* b = (TestBus*)c->user;
    a &= 0xFFFFFF;
    memcpy(b->mem + a, &v, (size_t)bytes);
    if (a < b->code_end && a + (uint32_t)bytes > b->code_first)
        c->code_changed = 1; /* running compiled code leaves before its next instruction */
    tb_note(c, a, v, 1, bytes);
}
static inline uint32_t tb_fetch(V810* c, uint32_t a)
{
    uint16_t v;
    memcpy(&v, ((TestBus*)c->user)->mem + (a & 0xFFFFFE), 2);
    return v;
}

#define V810_RD8(c, a) tb_read(c, a, 1)
#define V810_RD16(c, a) tb_read(c, a, 2)
#define V810_RD32(c, a) tb_read(c, a, 4)
#define V810_WR8(c, a, v) tb_write(c, a, v, 1)
#define V810_WR16(c, a, v) tb_write(c, a, v, 2)
#define V810_WR32(c, a, v) tb_write(c, a, v, 4)
#define V810_FETCH(c, a) tb_fetch(c, a)

#endif
