/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What recompiled V30MZ code (tools/v30mz/emit_blocks.py) needs besides v30mz_ops.h. */
#ifndef RECOMPARCH_V30MZ_BLOCKS_H
#define RECOMPARCH_V30MZ_BLOCKS_H

#include "v30mz_ops.h"

/* The same bytes can be reached with several pairs of segment and offset, and the offset is in the code (calls
 * save it). So a block fits where both its 20-bit address and its offset do; the segment is free. */
typedef struct V30Block
{
    uint32_t addr;             /* where execution may enter, 20 bits                       */
    uint16_t ip;               /* and its offset                                           */
    void (*run)(V30*);         /* goes on from c->ip, comes back with c->ip where it stopped */
    uint32_t first, size, crc; /* the program bytes it was made from                       */
} V30Block;

/* Before every instruction: leave when the time is up, an interrupt may have to be taken or every instruction is
 * to be followed by a trap. The interpreter outside sees to it. */
#define V30_CHECK(at)                                                      \
    if (c->cycles >= c->limit || (c->irq && c->intf) || c->tf)             \
    {                                                                      \
        c->ip = (at);                                                      \
        return;                                                            \
    }

#endif
