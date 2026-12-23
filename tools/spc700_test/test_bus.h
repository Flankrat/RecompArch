/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The smallest bus an SPC700 can have: 64 KB of plain memory and a list of every cycle. Also the
 * example of what a console has to provide. */
#ifndef RECOMPARCH_SPC700_TEST_BUS_H
#define RECOMPARCH_SPC700_TEST_BUS_H

#include "cpu8/test_support.h"
#include "spc700/spc700_state.h"

static inline TestMemory* tb(Spc700* c) { return (TestMemory*)c->user; }
static inline void tb_write(Spc700* c, uint32_t a, uint32_t v)
{
    if (tb(c)->Write(c->cycles, a, v))
        c->code_changed = 1; /* running compiled code leaves before its next instruction */
}
static inline void tb_idle(Spc700* c, uint32_t n)
{
    for (uint32_t k = 0; k < n; k++)
        tb(c)->log.push_back({c->cycles + k, 0, -1, 'i'});
}

#define SPC700_RD(c, a) tb(c)->Read((c)->cycles, a, 'r')
#define SPC700_RD_TIME(c, a) ((void)SPC700_RD(c, a))
#define SPC700_WR(c, a, v) tb_write(c, a, v)
#define SPC700_IDLE(c, n) tb_idle(c, n)

#endif
