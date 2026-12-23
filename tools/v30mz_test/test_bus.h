/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The smallest bus a V30MZ can have: 1 MB of plain memory laid out for speed as in a WonderSwan (the lowest 64 KB
 * fast and 16 bits wide, the next 64 KB 8 bits wide, a cartridge behind), ports that answer with a number made from
 * their address, and a sum over every access with its moment. Also the example of what a console has to provide. */
#ifndef RECOMPARCH_V30MZ_TEST_BUS_H
#define RECOMPARCH_V30MZ_TEST_BUS_H

#include "v30mz/v30mz_state.h"

typedef struct TestBus
{
    uint8_t* mem;                  /* 1 MB */
    uint8_t cart_word, slow_cart, slow_save, vector;
    uint32_t code_first, code_end; /* compiled code was made from what lies here */
    uint32_t count, sum;           /* accesses since both were set to 0 */
    uint32_t last_port, last_out;
    uint32_t undo_count;
    struct { uint32_t addr; uint8_t was; } undo[1 << 16]; /* so that a test can put memory back */
} TestBus;

static inline uint32_t tb_note(V30* c, uint32_t addr, uint32_t v, uint32_t kind)
{
    TestBus* b = (TestBus*)c->user;
    const uint32_t what[3] = {(uint32_t)c->cycles, addr | kind << 20, v};
    int i;
    b->count++;
    for (i = 0; i < 3; i++)
        b->sum = (b->sum ^ what[i]) * 16777619u, b->sum ^= b->sum >> 15;
    return v;
}
static inline uint32_t tb_peek(V30* c, uint32_t addr) { return ((TestBus*)c->user)->mem[addr & 0xFFFFF]; }
static inline void tb_poke(V30* c, uint32_t addr, uint32_t v)
{
    TestBus* b = (TestBus*)c->user;
    if (b->undo_count < 1 << 16)
        b->undo[b->undo_count].addr = addr, b->undo[b->undo_count++].was = b->mem[addr];
    b->mem[addr] = (uint8_t)v;
    if (addr >= b->code_first && addr < b->code_end)
        c->code_changed = 1; /* running compiled code leaves before its next instruction */
}
static inline void tb_wr16(V30* c, uint32_t addr, uint32_t v)
{
    tb_note(c, addr, v, 3);
    tb_poke(c, addr, v & 0xFF);
    tb_poke(c, addr + 1, v >> 8);
}
static inline uint32_t tb_port(uint32_t p) { return (p ^ p >> 8 ^ 0x5A) & 0xFF; }
static inline void tb_out(V30* c, uint32_t p, uint32_t v, uint32_t kind)
{
    TestBus* b = (TestBus*)c->user;
    b->last_port = p, b->last_out = v;
    tb_note(c, p, v, kind);
}

#define V30_FETCH(c, a) tb_peek(c, a)
#define V30_RD8(c, a) tb_note(c, a, tb_peek(c, a), 0)
#define V30_RD16(c, a) tb_note(c, a, tb_peek(c, a) | tb_peek(c, (a) + 1) << 8, 1)
#define V30_WR8(c, a, v) (tb_note(c, a, v, 2), tb_poke(c, a, v))
#define V30_WR16(c, a, v) tb_wr16(c, a, v)
#define V30_WORD_BUS(c, a) ((a) >> 16 == 0 || ((a) >> 16 > 1 && ((TestBus*)(c)->user)->cart_word))
#define V30_WAITS(c, a) ((a) >> 16 == 0 ? 1u : 1u + ((a) >> 16 == 1 ? ((TestBus*)(c)->user)->slow_save : ((TestBus*)(c)->user)->slow_cart))
#define V30_WORD_PORT(c, p) ((void)(c), (p) < 0xC0)
#define V30_IN8(c, p) tb_note(c, p, tb_port(p), 4)
#define V30_IN16(c, p) tb_note(c, p, tb_port(p) | tb_port((p) + 1) << 8, 5)
#define V30_OUT8(c, p, v) tb_out(c, p, v, 6)
#define V30_OUT16(c, p, v) tb_out(c, p, v, 7)
#define V30_VECTOR(c) (((TestBus*)(c)->user)->vector)

#endif
