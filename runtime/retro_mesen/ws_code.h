/* SPDX-License-Identifier: GPL-3.0-or-later */
/* How recompiled WonderSwan code (tools/ws/recompile.py) reaches the console that runs it: it calls the console through the
 * WsCodeBus its V30's `user` points to. The code may lie in the program or in a library of its own. The console: ws_machine.h. */
#ifndef RECOMPARCH_WS_CODE_H
#define RECOMPARCH_WS_CODE_H

#include "v30mz/v30mz_state.h"

typedef struct WsCodeBus
{
    /* one access each, whatever happens in it; word: 16 bits at once, 0 or 1 */
    uint32_t (*read)(V30* c, uint32_t addr, int word);
    void (*write)(V30* c, uint32_t addr, uint32_t value, int word);
    uint32_t (*in)(V30* c, uint32_t port, int word);
    void (*out)(V30* c, uint32_t port, uint32_t value, int word); /* afterwards c->limit is 0: the code has to come back */
    uint32_t (*vector)(V30* c);
    /* the program's bytes, as the processor fetches them ahead: 4 KB each, NULL where nothing answers */
    const uint8_t* pages[256];
    uint8_t waits[16], wide[16]; /* per 64 KB: clocks a fetch takes, and whether it brings two bytes */
} WsCodeBus;

static inline uint32_t ws_code_fetch(const WsCodeBus* b, uint32_t addr)
{
    const uint8_t* p = b->pages[addr >> 12 & 0xFF];
    return p ? p[addr & 0xFFF] : 0x90u;
}

/* A V30Block of a WonderSwan game: `addr` and `first` are places in the cartridge's file, not addresses. The same bank can be
 * mapped in several places, and the code in it is the same there; only its offsets (V30Block::ip) are built into it. The file
 * counts as ws_code_size() says, filled up at its beginning, because a cartridge's end is what the processor sees at the top. */
struct V30Block;
static inline uint32_t ws_code_size(uint32_t file_size)
{
    uint32_t size = 0x10000;
    while (size < file_size)
        size *= 2;
    return size;
}

#ifdef WS_CODE /* a file of recompiled code */
#define WS_BUS(c) ((const WsCodeBus*)(c)->user)
#define V30_RD8(c, a) (WS_BUS(c)->read(c, a, 0))
#define V30_RD16(c, a) (WS_BUS(c)->read(c, a, 1))
#define V30_WR8(c, a, v) (WS_BUS(c)->write(c, a, v, 0))
#define V30_WR16(c, a, v) (WS_BUS(c)->write(c, a, v, 1))
#define V30_FETCH(c, a) (ws_code_fetch(WS_BUS(c), a))
#define V30_WORD_BUS(c, a) (WS_BUS(c)->wide[(a) >> 16 & 15])
#define V30_WAITS(c, a) (WS_BUS(c)->waits[(a) >> 16 & 15])
#define V30_IN8(c, p) (WS_BUS(c)->in(c, p, 0))
#define V30_IN16(c, p) (WS_BUS(c)->in(c, p, 1))
#define V30_OUT8(c, p, v) (WS_BUS(c)->out(c, p, v, 0))
#define V30_OUT16(c, p, v) (WS_BUS(c)->out(c, p, v, 1))
#define V30_WORD_PORT(c, p) ((p) < 0xC0)
#define V30_VECTOR(c) (WS_BUS(c)->vector(c))
#include "v30mz/v30mz_blocks.h"
#endif
#endif
