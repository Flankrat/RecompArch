// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: the float unit's arithmetic for PPSSPP's interpreter, from the same file the recompiled code uses
// (runtime/psp/fpu_ops.h), so that an instruction gives the same bits whoever runs it. PPSSPP's own (August 2026) doesn't follow
// the rounding a game asks for, and gives 80000000 for numbers too large for an integer where a PSP gives 7FFFFFFF.
// tools/psp/ppsspp_cuts.py puts these in place of Int_FPU2op, Int_FPU3op and Int_FPUComp.
#pragma once
#undef near     // (Windows' headers)
#include "psp/fpu_ops.h"

template <class State> static inline void recomp_psp_float_one(State *mips, uint32_t op)
{
    const uint32_t a = mips->fi[op >> 11 & 31], mode = mips->fcr31 & FP_MODE;
    auto &to = mips->fi[op >> 6 & 31];
    switch (op & 63)
    {
    case 4: to = fp_sqrt(a, mode); break;
    case 5: to = a & 0x7FFFFFFFu; break;
    case 6: to = a; break;
    case 7: to = a ^ 0x80000000u; break;
    case 12: case 13: case 14: case 15: to = fp_to_int(a, op & 3); break;     // round trunc ceil floor
    case 32: to = fp_from_int(a, mode); break;
    case 36: to = fp_to_int(a, mips->fcr31); break;
    }
}

template <class State> static inline void recomp_psp_float_two(State *mips, uint32_t op)
{
    const uint32_t a = mips->fi[op >> 11 & 31], b = mips->fi[op >> 16 & 31], mode = mips->fcr31 & FP_MODE;
    auto &to = mips->fi[op >> 6 & 31];
    switch (op & 63)
    {
    case 0: to = fp_add(a, b, mode); break;
    case 1: to = fp_sub(a, b, mode); break;
    case 2: to = fp_mul(a, b, mode); break;
    case 3:
    {
        uint32_t control = mips->fcr31;
        const uint32_t q = fp_div(a, b, &control);
        mips->fcr31 = control;
        to = q;
        break;
    }
    }
}

template <class State> static inline void recomp_psp_float_compare(State *mips, uint32_t op)
{
    mips->fpcond = fp_compare(op & 15, mips->fi[op >> 11 & 31], mips->fi[op >> 16 & 31]);
}
