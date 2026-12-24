/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The smallest bus a 65816 can have: 16 MB of plain memory and a list of every cycle, all equally
 * long. Also the example of what a console has to provide. */
#ifndef RECOMPARCH_W65816_TEST_BUS_H
#define RECOMPARCH_W65816_TEST_BUS_H

#include "cpu8/test_support.h"
#include "w65816/w65816_state.h"

struct TestBus : TestMemory
{
    using TestMemory::TestMemory;
    uint64_t looked = 0;                           // when the interrupt lines were looked at last
    uint64_t irq_at = ~0ull, irq_end = ~0ull;      // the IRQ line is on from here to there
    uint64_t nmi_at = ~0ull;                       // and an NMI comes here
};

static inline TestBus* tb(W65816* c) { return (TestBus*)c->user; }
static inline void tb_write(W65816* c, uint32_t a, uint32_t v)
{
    if (tb(c)->Write(c->cycles, a, v))
        c->code_changed = 1; /* running compiled code leaves before its next instruction */
}
static inline void tb_sync(W65816* c)
{
    TestBus* b = tb(c);
    b->looked = c->cycles;
    c->irq_line = c->cycles >= b->irq_at && c->cycles < b->irq_end;
    if (c->cycles >= b->nmi_at)
        c->nmi_pending = 1, b->nmi_at = ~0ull;
}

#define W65816_RD(c, a) tb(c)->Read((c)->cycles, a, 'r')
#define W65816_RD_TIME(c, a, v) ((void)W65816_RD(c, a))
#define W65816_WR(c, a, v) tb_write(c, a, v)
#define W65816_IDLE(c) tb(c)->log.push_back({(c)->cycles, 0, -1, 'i'})
#define W65816_COST(c, a) 1
#define W65816_COST_IDLE 1
#define W65816_SYNC(c) tb_sync(c)

#endif
