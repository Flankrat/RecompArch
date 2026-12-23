/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The Virtual Boy's memory as its processor sees it: the bus header runtime/v810/v810_ops.h asks for.
 * Plain C without the C library, so a game's recompiled code can be built from it too.
 *
 * 27 address lines, so everything repeats 32 times. Work memory, cartridge memory and the cartridge are
 * reached directly, everything else through three functions of the console (vb_console.cpp). The data bus
 * is 16 bits wide: a word is two accesses, lower half first, at the same moment (as in Beetle VB).
 * Little-endian computers only. */
#ifndef RECOMPARCH_VB_BUS_H
#define RECOMPARCH_VB_BUS_H

#include "v810/v810_state.h"

typedef struct VbBus /* what V810::user points to */
{
    uint8_t* work;       /* 64 KB at 0x05000000 */
    uint8_t* save;       /* 64 KB at 0x06000000 */
    const uint8_t* rom;  /* rom_mask + 1 bytes at 0x07000000 */
    uint32_t rom_mask;   /* a power of two less one, at least 0xFFFF */
    uint32_t (*read)(V810* c, uint32_t addr, uint32_t bytes); /* bytes: 1 or 2 */
    void (*write)(V810* c, uint32_t addr, uint32_t value, uint32_t bytes);
} VbBus;

static inline const uint8_t* vb_direct(const VbBus* b, uint32_t a)
{
    switch (a >> 24 & 7)
    {
    case 5: return b->work + (a & 0xFFFF);
    case 6: return b->save + (a & 0xFFFF);
    case 7: return b->rom + (a & b->rom_mask);
    default: return 0;
    }
}
static inline uint32_t vb_read8(V810* c, uint32_t a)
{
    const VbBus* b = (const VbBus*)c->user;
    const uint8_t* p = vb_direct(b, a);
    return p ? *p : b->read(c, a, 1) & 0xFF;
}
static inline uint32_t vb_read16(V810* c, uint32_t a) /* a is even */
{
    const VbBus* b = (const VbBus*)c->user;
    const uint8_t* p = vb_direct(b, a);
    return p ? (uint32_t)p[0] | (uint32_t)p[1] << 8 : b->read(c, a, 2) & 0xFFFF;
}
static inline uint32_t vb_read32(V810* c, uint32_t a) /* a multiple of four */
{
    uint32_t low = vb_read16(c, a);
    return low | vb_read16(c, a + 2) << 16;
}
static inline void vb_write8(V810* c, uint32_t a, uint32_t v)
{
    const VbBus* b = (const VbBus*)c->user;
    switch (a >> 24 & 7)
    {
    case 5: b->work[a & 0xFFFF] = (uint8_t)v; break;
    case 6: b->save[a & 0xFFFF] = (uint8_t)v; break;
    case 7: break;
    default: b->write(c, a, v & 0xFF, 1); break;
    }
}
static inline void vb_write16(V810* c, uint32_t a, uint32_t v)
{
    const VbBus* b = (const VbBus*)c->user;
    uint8_t* p;
    switch (a >> 24 & 7)
    {
    case 5: p = b->work + (a & 0xFFFF); break;
    case 6: p = b->save + (a & 0xFFFF); break;
    case 7: return;
    default: b->write(c, a, v & 0xFFFF, 2); return;
    }
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}
static inline void vb_write32(V810* c, uint32_t a, uint32_t v)
{
    vb_write16(c, a, v & 0xFFFF);
    vb_write16(c, a + 2, v >> 16);
}

#define V810_RD8(c, a) vb_read8(c, a)
#define V810_RD16(c, a) vb_read16(c, a)
#define V810_RD32(c, a) vb_read32(c, a)
#define V810_WR8(c, a, v) vb_write8(c, a, v)
#define V810_WR16(c, a, v) vb_write16(c, a, v)
#define V810_WR32(c, a, v) vb_write32(c, a, v)
#define V810_FETCH(c, a) vb_read16(c, a)
/* As Beetle VB: behind HALT the processor goes on until the time to the next event is up; RunProcessor (vb_console.cpp)
 * then sets halt_wait, and only from there on does it stop. */
#define V810_HALT_STOPS(c) ((c)->halt_wait)

#endif
