/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What the C files of a SNES game's library include (tools/snes/library.py). The library holds nothing but this game's
 * functions for the main processor; they reach the console through the table it is given (snes_library.h), where code inside
 * the program calls snes_code.h's functions directly. */
#ifndef RECOMPARCH_SNES_GAME_H
#define RECOMPARCH_SNES_GAME_H

#include "snes_library.h"

/* Seen by the library's other files, not by the program */
#ifdef _WIN32
#define HIDDEN
#else
#define HIDDEN __attribute__((visibility("hidden")))
#endif
extern HIDDEN const SnesCodeBus* snes_bus;
extern HIDDEN uint64_t snes_instructions;

/* The bus header w65816_ops.h asks for; the time as in snes_code.h: what the console's clock says afterwards */
#define SNES_TOOK(c) (*(const uint64_t*)(c)->user - (c)->cycles)
#define W65816_RD(c, a) snes_bus->rd(c, a)
#define W65816_RD_TIME(c, a, v) snes_bus->rd_known(c, a)
#define W65816_WR(c, a, v) snes_bus->wr(c, a, v)
#define W65816_IDLE(c) snes_bus->idle(c)
#define W65816_COST(c, a) SNES_TOOK(c)
#define W65816_COST_IDLE SNES_TOOK(c)
#define W65816_SYNC(c) snes_bus->sync(c)
#include "w65816/w65816_blocks.h"

/* Every instruction asks first whether to leave (W65816_CHECK); those that go on are counted */
static inline int snes_leaves(const W65816* c)
{
    if (c->cycles >= c->limit || c->take || c->code_changed)
        return 1;
    snes_instructions++;
    return 0;
}
#undef W65816_CHECK
#define W65816_CHECK(at)                                                                                     \
    if (snes_leaves(c))                                                                                      \
    {                                                                                                        \
        W65816_HERE(at);                                                                                     \
        return;                                                                                              \
    }

#endif
