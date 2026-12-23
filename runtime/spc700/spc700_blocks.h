/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What recompiled SPC700 code (tools/spc700/emit_blocks.py) needs besides spc700_ops.h. */
#ifndef RECOMPARCH_SPC700_BLOCKS_H
#define RECOMPARCH_SPC700_BLOCKS_H

#include "spc700_ops.h"

typedef struct Spc700Block
{
    uint32_t addr;        /* where execution may enter                                    */
    void (*run)(Spc700*); /* goes on from c->pc, comes back with c->pc where it stopped    */
    uint32_t first, size, crc; /* the program bytes it was made from                       */
} Spc700Block;

/* Notes where the code stopped. */
#define SPC700_HERE(at) (c->pc = (uint16_t)(at))

/* Before every instruction: leave when the time is up or the bus has noticed a change to compiled
 * code (code_changed). The dispatcher outside sets that back to 0 and checks the CRCs of the
 * functions concerned. */
#define SPC700_CHECK(at)                                                                                     \
    if (c->cycles >= c->limit || c->code_changed)                                                            \
    {                                                                                                        \
        SPC700_HERE(at);                                                                                     \
        return;                                                                                              \
    }

#endif
