/* SPDX-License-Identifier: GPL-3.0-or-later */
/* mips_run.h: finds compiled code by address and content, runs it, and lets the interpreter do
 * the rest. Included by one C or C++ file of each console, after its bus header and its
 * interpreter, with
 *
 *   MIPS_INTERP_STEP(s)          runs one instruction (default: r3000a_step)
 *   MIPS_NOTE_INTERPRETED(s, pc) optional: called for every interpreted instruction
 *   MIPS_MUST_INTERPRET(s)       optional: 1 while the processor is in a state compiled code doesn't
 *                                know (a PSP vector prefix that waits for its instruction)
 *
 * and what mips_code.h, which finds the compiled code, asks for.
 */
#ifndef RECOMPARCH_MIPS_RUN_H
#define RECOMPARCH_MIPS_RUN_H

#include "mips_code.h"
#include "mips_state.h"
#include "r3000a_cop0.h"

#ifndef MIPS_INTERP_STEP
#define MIPS_INTERP_STEP(s) r3000a_step(s)
#endif
#ifndef MIPS_NOTE_INTERPRETED
#define MIPS_NOTE_INTERPRETED(s, pc) ((void)0)
#endif

#ifndef MIPS_MUST_INTERPRET
#define MIPS_MUST_INTERPRET(s) 0
#endif

/* runs until s->cycles reaches `until` (a block may end a few cycles after it) */
static inline void mips_run(MipsState* s, int64_t until)
{
    while (s->cycles < until)
    {
        s->limit = until; /* (a store into code pulls it in) */
        if (s->pend_reg && !s->slot)
        {
            /* compiled code left with a load on its way (one in the delay slot of `jr ra`): it can
             * land now unless the instruction here names its register */
            uint32_t w = 0;
            if (MIPS_FETCH(s, s->pc, &w) && (w >> 21 & 31) != s->pend_reg && (w >> 16 & 31) != s->pend_reg)
            {
                s->r[s->pend_reg] = s->pend_val;
                s->pend_reg = 0;
            }
        }
        if (!s->slot && !s->pend_reg)
        {
            MipsFn fn = NULL;
            if (mips_irq_due(s))
            {
#ifndef R3000A_NO_GTE
                /* an interrupt at a geometry command: the processor runs the command AND leaves
                 * EPC at it; the system's handler knows and skips it */
                uint32_t w = 0;
                if (MIPS_FETCH(s, s->pc, &w) && (w & 0xFE000000u) == 0x4A000000u && mips_cop_usable(s, 2))
                    MIPS_COP2_OP(s, w, 0);
#endif
                mips_raise(s, MIPS_EXC_INT, s->pc, 0, 0);
                continue;
            }
            if (!s->interp_next && !MIPS_MUST_INTERPRET(s)) fn = mips_code_find(s, s->pc);
            s->interp_next = 0;
            if (fn)
            {
                fn(s);
                s->npc = s->pc + 4;
                continue;
            }
        }
        MIPS_NOTE_INTERPRETED(s, s->pc);
        s->interpreted++;
        MIPS_INTERP_STEP(s);
    }
}

#endif
