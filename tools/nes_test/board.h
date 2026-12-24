/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A 6502 with 32 KB of memory and a cartridge whose program is switched in banks, as far as the
 * recompiler cares: which part of the program is where. No picture, no sound. Six kinds of board, by
 * their usual numbers: 0 (nothing switched), 2 (16 KB), 4 (8 KB, MMC3), 7 (32 KB), 31 (4 KB), 305 (2 KB,
 * the first bank last; its windows below 8000, the only ones that are switched, are left out). Written
 * from their descriptions in the NESdev wiki. It is also the example of how a console tells recompiled
 * code that a bank is gone. */
#ifndef RECOMPARCH_NES_TEST_BOARD_H
#define RECOMPARCH_NES_TEST_BOARD_H

#include "m6502/m6502_state.h"

typedef struct BoardAccess
{
    uint64_t at;
    uint32_t what; /* address, data, 1 for a write */
} BoardAccess;

typedef struct Board
{
    uint8_t ram[0x8000];
    const uint8_t* prg;
    uint32_t prg_size, mapper;
    uint8_t reg[8];        /* what the program last chose */
    uint32_t place[16];    /* for each 2 KB from 8000 on: where in the program they come from */
    uint32_t first, last;  /* the addresses the running recompiled function was made from */
    uint64_t irq_from, irq_to, nmi_at;
    BoardAccess log[1024];
    uint32_t count;
} Board;

static inline uint32_t board_where(void* user, uint32_t a)
{
    const Board* b = (const Board*)user;
    return a < 0x8000 || a > 0xFFFF ? 0xFFFFFFFFu : b->place[(a >> 11) & 15] + (a & 0x7FF);
}

/* Shows the banks the registers name. 1: something the running function was made from has changed. */
static inline int board_map(Board* b)
{
    int k, changed = 0;
    for (k = 0; k < 16; k++)
    {
        const uint32_t at = (uint32_t)k << 11, first = 0x8000 + at;
        uint32_t place;
        switch (b->mapper)
        {
        case 2: place = k < 8 ? b->reg[0] * 0x4000u + at : b->prg_size - 0x8000 + at; break;
        case 7: place = b->reg[0] * 0x8000u + at; break;
        case 31: place = b->reg[k >> 1] * 0x1000u + (at & 0x800); break;
        case 305: place = (15u - (uint32_t)k) * 0x800; break;
        case 4: /* the window at 8000 and the one at C000 change places with bit 6 of the first register */
        {
            const uint32_t window = (uint32_t)k >> 2, turned = (b->reg[0] >> 6) & 1;
            const uint32_t bank = window == 1               ? b->reg[7]
                                  : window == 3             ? b->prg_size / 0x2000 - 1
                                  : (window == 2) == turned ? b->reg[6]
                                                            : b->prg_size / 0x2000 - 2;
            place = bank * 0x2000 + (at & 0x1800);
            break;
        }
        default: place = at; break;
        }
        place %= b->prg_size;
        if (place != b->place[k] && first <= b->last && first + 0x7FF >= b->first)
            changed = 1;
        b->place[k] = place;
    }
    return changed;
}

static inline void board_select(M6502* c, uint32_t a, uint32_t v)
{
    Board* b = (Board*)c->user;
    if (b->mapper == 31 && a >= 0x5FF8 && a < 0x6000)
        b->reg[a & 7] = (uint8_t)v;
    else if ((b->mapper == 2 || b->mapper == 7) && a >= 0x8000)
        b->reg[0] = (uint8_t)(b->mapper == 7 ? v & 7 : v);
    else if (b->mapper == 4 && a >= 0x8000 && a < 0xA000)
    {
        if (!(a & 1))
            b->reg[0] = (uint8_t)v;
        else if ((b->reg[0] & 7) >= 6)
            b->reg[b->reg[0] & 7] = (uint8_t)v;
    }
    else
        return;
    if (board_map(b))
        c->code_changed = 1; /* the running function stops before its next instruction */
}

static inline uint32_t board_cycle(M6502* c, uint32_t a, uint32_t v, uint32_t write)
{
    Board* b = (Board*)c->user;
    if (b->count < 1024)
    {
        b->log[b->count].at = c->cycles;
        b->log[b->count++].what = a | v << 16 | write << 24;
    }
    c->lines &= (uint8_t)~M6502_IRQ;
    if (c->cycles >= b->irq_from && c->cycles < b->irq_to)
        c->lines |= M6502_IRQ;
    if (c->cycles == b->nmi_at)
        c->lines |= M6502_NMI;
    return v;
}
static inline uint32_t board_rd(M6502* c, uint32_t a)
{
    const Board* b = (const Board*)c->user;
    return board_cycle(c, a, a < 0x8000 ? b->ram[a] : b->prg[board_where(c->user, a)], 0);
}
static inline void board_wr(M6502* c, uint32_t a, uint32_t v)
{
    if (a < 0x8000)
        ((Board*)c->user)->ram[a] = (uint8_t)v;
    board_select(c, a, v);
    board_cycle(c, a, v, 1);
}

#define M6502_RD(c, a) board_rd(c, a)
#define M6502_KNOWN(c, a, v) ((void)board_cycle(c, a, v, 0))
#define M6502_WR(c, a, v) board_wr(c, a, v)

#endif
