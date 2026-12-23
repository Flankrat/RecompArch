/* SPDX-License-Identifier: GPL-3.0-or-later */
/* r3000a_cop0.h: exceptions and the system coprocessor of the R3000A. */
#ifndef RECOMPARCH_R3000A_COP0_H
#define RECOMPARCH_R3000A_COP0_H

#include "mips_state.h"

/* An exception at the instruction `pc` (`slot`: it is in a delay slot, so the branch before it is
 * what runs again). Status keeps a stack of three (interrupts on, user mode) pairs: push it, then
 * go to the handler. `cop`: the coprocessor, for "coprocessor unusable". */
static inline void mips_raise(MipsState* s, uint32_t code, uint32_t pc, uint32_t slot, uint32_t cop)
{
    uint32_t* c = s->cop0;
    c[MIPS_C0_CAUSE] = (c[MIPS_C0_CAUSE] & 0xFF00u) | code << 2 | cop << 28 | slot << 31;
    c[MIPS_C0_EPC] = slot ? pc - 4 : pc;
    c[MIPS_C0_STATUS] = (c[MIPS_C0_STATUS] & ~0x3Fu) | (c[MIPS_C0_STATUS] & 0xFu) << 2;
    s->pc = (c[MIPS_C0_STATUS] & 1u << 22) ? 0xBFC00180u : 0x80000080u;
    s->npc = s->pc + 4;
    s->slot = 0;
    s->pend_reg = 0;
}

/* RFE: pops the stack (the oldest pair stays) */
static inline void mips_rfe(MipsState* s)
{
    uint32_t* c = s->cop0;
    c[MIPS_C0_STATUS] = (c[MIPS_C0_STATUS] & ~0xFu) | (c[MIPS_C0_STATUS] >> 2 & 0xFu);
}

/* whether coprocessor n may be used: its Status bit; the system one also always in kernel mode */
static inline int mips_cop_usable(const MipsState* s, unsigned n)
{
    const uint32_t status = s->cop0[MIPS_C0_STATUS];
    return (status >> (28 + n) & 1) || (n == 0 && !(status & 2));
}

#ifndef MIPS_COP0_READ
#define MIPS_COP0_READ(s, reg) ((s)->cop0[reg])
#define MIPS_COP0_WRITE(s, reg, value) mips_cop0_write(s, reg, value)
#endif
static inline void mips_cop0_write(MipsState* s, uint32_t reg, uint32_t value)
{
    if (reg == MIPS_C0_CAUSE) /* only the two software interrupts */
        s->cop0[reg] = (s->cop0[reg] & ~0x300u) | (value & 0x300u);
    else if (reg != MIPS_C0_BADVADDR && reg != MIPS_C0_EPC && reg != MIPS_C0_PRID)
        s->cop0[reg] = value;
}

static inline int mips_irq_due(const MipsState* s)
{
    return (s->cop0[MIPS_C0_STATUS] & 1) && (s->cop0[MIPS_C0_STATUS] & s->cop0[MIPS_C0_CAUSE] & 0xFF00u);
}

#endif
