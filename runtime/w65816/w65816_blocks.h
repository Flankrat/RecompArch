/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What recompiled 65816 code (tools/w65816/emit_blocks.py) needs besides w65816_ops.h. */
#ifndef RECOMPARCH_W65816_BLOCKS_H
#define RECOMPARCH_W65816_BLOCKS_H

#include "w65816_ops.h"

/* A place in a program: the 24-bit address, and above it the mode (W65816_MODE), because the same bytes
 * mean other instructions in another mode. */
#define W65816_KEY(c) (W65816_MODE(c) << 24 | (uint32_t)(c)->pb << 16 | (c)->pc)

typedef struct W65816Block
{
    uint32_t addr;        /* where execution may enter, as in W65816_KEY                   */
    void (*run)(W65816*); /* goes on from there, comes back with the registers right        */
    uint32_t first, size, crc; /* the program bytes it was made from, by 24-bit address    */
} W65816Block;

/* Notes where the code stopped; bank and mode are always up to date. */
#define W65816_HERE(at) (c->pc = (uint16_t)(at))

/* Before every instruction: leave when the time is up, an interrupt is to be taken, or the bus has
 * noticed a change to compiled code (code_changed). The dispatcher outside sees to it; after code_changed
 * it sets that back to 0 and checks the CRCs of the functions concerned. */
#define W65816_CHECK(at)                                                                                     \
    if (c->cycles >= c->limit || c->take || c->code_changed)                                                 \
    {                                                                                                        \
        W65816_HERE(at);                                                                                     \
        return;                                                                                              \
    }

/* Behind PLP and XCE: go on only if the processor is in the mode the code was made for. */
#define W65816_EXPECT(mode, at)                                                                              \
    if (W65816_MODE(c) != (mode))                                                                            \
    {                                                                                                        \
        W65816_HERE(at);                                                                                     \
        return;                                                                                              \
    }

#endif
