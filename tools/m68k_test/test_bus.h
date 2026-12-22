/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The smallest bus a 68000 can have: 16 MB of plain memory, and a list of every access with the
 * moment it started. The tests use it; it is also the example of what a console has to provide. */
#ifndef RECOMPARCH_M68K_TEST_BUS_H
#define RECOMPARCH_M68K_TEST_BUS_H

#include "m68k/m68k_state.h"

typedef struct BusAccess
{
    uint64_t at;   /* c->cycles when it started */
    uint32_t addr; /* a byte access keeps its odd address */
    uint16_t data;
    uint8_t fc, write, bytes;
} BusAccess;

typedef struct TestBus
{
    uint8_t* mem; /* 16 MB, as the 68000 sees it: high byte first */
    BusAccess log[256];
    uint32_t count;
    uint32_t resets;
    uint32_t keep_log;
    uint32_t code_first, code_end; /* compiled code was made from what lies here */
} TestBus;

static inline void tb_note(M68k* c, uint32_t a, uint32_t v, uint32_t fc, int write, int bytes)
{
    TestBus* b = (TestBus*)c->user;
    if (b->keep_log && b->count < 256)
    {
        BusAccess* e = &b->log[b->count++];
        e->at = c->cycles;
        e->addr = a;
        e->data = (uint16_t)v;
        e->fc = (uint8_t)fc;
        e->write = (uint8_t)write;
        e->bytes = (uint8_t)bytes;
    }
}
static inline uint32_t tb_rd16(M68k* c, uint32_t a, uint32_t fc)
{
    const uint8_t* m = ((TestBus*)c->user)->mem;
    uint32_t v = (uint32_t)m[a] << 8 | m[a + 1];
    tb_note(c, a, v, fc, 0, 2);
    return v;
}
static inline uint32_t tb_rd8(M68k* c, uint32_t a, uint32_t fc)
{
    uint32_t v = ((TestBus*)c->user)->mem[a];
    tb_note(c, a, v, fc, 0, 1);
    return v;
}
static inline void tb_watch(M68k* c, uint32_t a)
{
    const TestBus* b = (const TestBus*)c->user;
    if (a >= b->code_first && a < b->code_end)
        m68k_code_changed(c); /* running compiled code leaves before its next instruction */
}
static inline void tb_wr16(M68k* c, uint32_t a, uint32_t v, uint32_t fc)
{
    uint8_t* m = ((TestBus*)c->user)->mem;
    m[a] = (uint8_t)(v >> 8);
    m[a + 1] = (uint8_t)v;
    tb_note(c, a, v, fc, 1, 2);
    tb_watch(c, a);
}
static inline void tb_wr8(M68k* c, uint32_t a, uint32_t v, uint32_t fc)
{
    ((TestBus*)c->user)->mem[a] = (uint8_t)v;
    tb_note(c, a, v, fc, 1, 1);
    tb_watch(c, a);
}
static inline uint32_t tb_tas(M68k* c, uint32_t a, uint32_t fc)
{
    uint32_t v = tb_rd8(c, a, fc);
    c->cycles += 6;
    tb_wr8(c, a, v | 0x80, fc);
    c->cycles -= 6;
    return v;
}

#define M68K_RD16(c, a, fc) tb_rd16(c, a, fc)
#define M68K_RD8(c, a, fc) tb_rd8(c, a, fc)
#define M68K_WR16(c, a, v, fc) tb_wr16(c, a, v, fc)
#define M68K_WR8(c, a, v, fc) tb_wr8(c, a, v, fc)
#define M68K_IFETCH(c, a) tb_rd16(c, a, (c)->s ? 6 : 2)
#define M68K_IFETCH_TIME(c, a) ((void)tb_rd16(c, a, (c)->s ? 6 : 2))
#define M68K_IFETCH_WORD(c, a) \
    ((uint32_t)((TestBus*)(c)->user)->mem[(a) & 0xFFFFFF] << 8 | ((TestBus*)(c)->user)->mem[((a) + 1) & 0xFFFFFF])
#define M68K_IDLE(c, n) ((void)(c), (void)(n))
#define M68K_TAS(c, a, fc) tb_tas(c, a, fc)
#define M68K_IACK(c, level) (24u + (level))
#define M68K_RESET_LINE(c) ((void)((TestBus*)(c)->user)->resets++)

#endif
