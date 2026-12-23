// SPDX-License-Identifier: GPL-3.0-or-later
//
// Joins the PlayStation 2's main processor (ee_ops.h) to the shared MIPS front end: what the code
// tools/mips/emit.py writes, and the lookup of runtime/mips/mips_code.h, see of it. Included by the
// generated files (as their "bus" header) and by whoever runs them. All of it is C++. The functions are `static`: code
// built for two kinds of processor into one program must not share them (the linker would keep only one of the two).
#pragma once
#include "ee_interp.h"

#define MIPS_STATE_FROM_CONSOLE
typedef ee::State MipsState;

#define R32(n) (s->r[n].w[0])
#define W32(n, v) ee::Set32(*s, n, v)

// A branch whose condition depends on the time: `left` cycles are charged already but not run yet.
template <auto CONDITION> static inline bool EeOnTime(ee::State& s, uint32_t word, int left)
{
    s.cycles -= left;
    const bool taken = CONDITION(s, word);
    s.cycles += left;
    return taken;
}

// Only plain memory holds code. 16-byte lines, the scratchpad's after those of the RAM.
static inline uint8_t* EeCodeAt(ee::State& s, uint32_t address, uint32_t size)
{
    const uint32_t memory = address >> 28 == 7 ? ee::SCRATCH_SIZE : ee::RAM_SIZE, at = address & (memory - 1);
    return size <= memory - at ? ee::Direct(s, address) : nullptr;
}
#define MIPS_CODE_PTR(s, a, len) EeCodeAt(*(s), a, len)
#define MIPS_CODE_LINE(a) (((a) >> 28 == 7 ? ee::RAM_SIZE + ((a) & (ee::SCRATCH_SIZE - 1)) : (a) & (ee::RAM_SIZE - 1)) >> 4)
#define MIPS_CODE_LINES ((ee::RAM_SIZE + ee::SCRATCH_SIZE) >> 4)

#include "../mips/mips_state.h"
