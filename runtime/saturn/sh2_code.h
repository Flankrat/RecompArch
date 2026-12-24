/* sh7095.h, sh7095.inc, sh7095_ops.inc:
**  Copyright (C) 2015-2020 Mednafen Team
**
** This program is free software; you can redistribute it and/or
** modify it under the terms of the GNU General Public License
** as published by the Free Software Foundation; either version 2
** of the License, or (at your option) any later version.
**
** This program is distributed in the hope that it will be useful,
** but WITHOUT ANY WARRANTY; without even the implied warranty of
** MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
** GNU General Public License for more details.
**
** You should have received a copy of the GNU General Public License
** along with this program; if not, write to the Free Software Foundation, Inc.,
** 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA.
*/
// SPDX-License-Identifier: GPL-2.0-or-later
//
// Modified for RecompArch (Dec 2026): the Saturn's SH-2 processors as compiled game code sees them. The console's timing
// rules (what an instruction costs, which registers make the next one wait) and MAC.L/MAC.W are those of Mednafen 1.32.1's
// interpreter, written again for code whose instructions are known beforehand. Two users:
//   - code written by tools/saturn_sh2.py from a program's machine code: one C function per piece of guest code. It is
//     compiled on the player's PC without any C or C++ library (tools/build_rom_code.py), so this file is C as well;
//   - Mednafen's processor class (mednafen/ss/sh7095.h), which has these registers as its base class. So compiled code and
//     the interpreter work on the same state and can take over from each other after any instruction (sh2_run.inc).
// Names in Mednafen's style (R, PC, timestamp ...) are the ones its code uses.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
namespace saturn {
#endif

typedef struct Sh2 Sh2;
struct Sh2
{
    uint32_t R[16];
    uint32_t PC;                    // between two instructions: the next one's address + 4
    union { struct { uint32_t SR, GBR, VBR; }; uint32_t CtrlRegs[3]; };
    int32_t timestamp;              // the processor's clock
    int32_t MA_until, MM_until;     // when the memory stage and the multiplier are free again
    int32_t write_finish_timestamp;
    union { struct { uint32_t MACH, MACL, PR; }; uint32_t SysRegs[3]; };
    uint32_t EPending;              // an exception or a halt waits
    uint32_t Pipe_ID, Pipe_IF;      // the next instruction (with its operation number and what waits), and the one after it
    int32_t WB_until[16];           // when a loaded register can be used

    // ---- from here on for compiled code only
    int32_t stop;         // compiled code gives way once the clock is here; INT32_MIN: right after this instruction
    int32_t prev;         // the clock before the last instruction
    uint32_t left_at;     // where compiled code gave way: a SatLeft and the place
    uint64_t compiled;    // instructions run compiled ...
    uint64_t interpreted; // ... and in the interpreter
    // Every access goes through Mednafen's own functions, with cache, bus and waiting. They set `stop` again.
    uint32_t (*read8)(Sh2*, uint32_t address);
    uint32_t (*read16)(Sh2*, uint32_t address);
    uint32_t (*read32)(Sh2*, uint32_t address);
    uint32_t (*pool16)(Sh2*, uint32_t address); // a constant beside the code (the cache counts it as an instruction)
    uint32_t (*pool32)(Sh2*, uint32_t address);
    void (*write8)(Sh2*, uint32_t address, uint32_t value);
    void (*write16)(Sh2*, uint32_t address, uint32_t value);
    void (*write32)(Sh2*, uint32_t address, uint32_t value);
    void (*sr_written)(Sh2*);       // an interrupt may be allowed now
    // Reads the two instructions at `address` into Pipe_ID and Pipe_IF; `held`: Pipe_IF already holds the first.
    void (*fetch)(Sh2*, uint32_t address, bool held);
};

// How compiled code left: left_at's low 3 bits. The rest is the place: words from the piece's start, times 8.
enum SatLeft
{
    kSatNot = 0,     // compiled code isn't in charge: Pipe_ID and Pipe_IF count
    kSatBefore = 1,  // before the instruction at the place
    kSatSlot = 2,    // before the delay slot at the place; PC is the branch's target + 2
    kSatGone = 3,    // out of this piece; PC is the next instruction's address + 4
    kSatFetched = 4, // the same, and Pipe_ID and Pipe_IF already hold the two instructions there (a store came after)
    kSatHold = 5,    // before the instruction at the place, straight after one that keeps interrupts out
    kSatGive = 6     // before the instruction at the place, which is one for the interpreter
};

enum SatWord { kSatCode = 1, kSatEntry = 2 }; // memory must hold this word; the piece can be entered here

// One piece of compiled code. It may run while memory holds the words it was made from.
typedef struct SatCode
{
    uint32_t start, words;
    const uint16_t* code;
    const uint8_t* kind;              // SatWord, per word
    void (*run)(Sh2* c, uint32_t at); // at: as left_at, kSatBefore or kSatSlot
} SatCode;

#define SATURN_CODE_ABI 1u             // changes with anything above
typedef struct SatLibrary { uint32_t abi, count; const SatCode* pieces; } SatLibrary;
// The library's table (tools/saturn_sh2.py writes it); what the family asks the library for is saturn_code, which gives this.
#ifndef __cplusplus
const SatLibrary* saturn_library(void);
#else
} // namespace saturn
#endif

// ---- what the generated functions are made of
#ifdef SATURN_GENERATED
// The registers live in a ShCpu (runtime/superh, shared with the Dreamcast) of the function's own while it runs, which the
// C++ compiler takes apart into plain variables. Memory goes through the processor `c`.
#define SH_FETCH(cpu, a) 0
#define SH_RD8(cpu, a) (a)     // (sh_state.h has functions that reach memory by themselves; none is used here)
#define SH_RD16(cpu, a) (a)
#define SH_RD32(cpu, a) (a)
#define SH_WR8(cpu, a, v) ((void)(a), (void)(v))
#define SH_WR16(cpu, a, v) ((void)(a), (void)(v))
#define SH_WR32(cpu, a, v) ((void)(a), (void)(v))
#include "superh/sh_state.h"
#undef SH_RD8
#undef SH_RD16
#undef SH_RD32
#undef SH_WR8
#undef SH_WR16
#undef SH_WR32

#define SAT_TO_BUS() (c->timestamp = ts, c->MA_until = ma, c->prev = prev)
#define SAT_FROM_BUS() (ts = c->timestamp, ma = c->MA_until, stop = c->stop)
#define SAT_READ(f, a) (__extension__({ const uint32_t a_ = (a); SAT_TO_BUS(); const uint32_t v_ = c->f(c, a_); SAT_FROM_BUS(); v_; }))
#define SAT_WRITE(f, a, v) do { const uint32_t a_ = (a), w_ = (v); SAT_TO_BUS(); c->f(c, a_, w_); SAT_FROM_BUS(); } while (0)
#define SH_RD8(cpu, a) SAT_READ(read8, a)
#define SH_RD16(cpu, a) SAT_READ(read16, a)
#define SH_RD32(cpu, a) SAT_READ(read32, a)
#define SAT_POOL16(a) SAT_READ(pool16, a)
#define SAT_POOL32(a) SAT_READ(pool32, a)
#define SH_WR8(cpu, a, v) SAT_WRITE(write8, a, v)
#define SH_WR16(cpu, a, v) SAT_WRITE(write16, a, v)
#define SH_WR32(cpu, a, v) SAT_WRITE(write32, a, v)

#define SAT_WAIT(until) do { const int32_t u_ = (until); if (ts < u_) ts = u_; } while (0)
#define SAT_USES(n) SAT_WAIT(c->WB_until[n])
#define SAT_LOADED(n) ((void)(c->WB_until[n] = ma + 1))
// a multiplication takes the memory stage once the multiplier is free
#define SAT_MULTIPLY(cycles) do { if (ma < c->MM_until) ma = c->MM_until; if (ma < ts + 1) ma = ts + 1; c->MM_until = ma + (cycles); } while (0)
#define SAT_LEAVE(at) do { left = (at); goto out; } while (0)
#define SAT_CHECK(at) do { if (SH_UNLIKELY(ts >= stop)) SAT_LEAVE(at); } while (0)

// MAC.L and MAC.W as Mednafen has them: they saturate towards the product's sign, and MAC.L looks at the whole 64-bit sum.
static inline void sat_macl(ShCpu* cpu, uint32_t a, uint32_t b)
{
    uint64_t sum = (((uint64_t)cpu->mach << 32) | cpu->macl) + (uint64_t)((int64_t)(int32_t)a * (int32_t)b);
    if ((cpu->sr & SH_SR_S) && sum > 0x00007FFFFFFFFFFFull && sum < 0xFFFF800000000000ull)
        sum = (int32_t)(a ^ b) < 0 ? 0xFFFF800000000000ull : 0x00007FFFFFFFFFFFull;
    cpu->macl = (uint32_t)sum;
    cpu->mach = (uint32_t)(sum >> 32);
}
// DIV1 Rn,Rn: the SH-2 takes the divisor after the shift, as Mednafen has it (sh_div1, made for the SH-4 too, before it).
// The makers' public manuals say the same: SH-1/SH-2/SH-DSP software manual 6.1.19, SH-4 software manual 9.19.
static inline void sat_div1_same(ShCpu* cpu, uint32_t n)
{
    const uint32_t old_q = cpu->sr >> 8 & 1, m = cpu->sr >> 9 & 1, top = cpu->r[n] >> 31, v = cpu->r[n] << 1 | cpu->t;
    const uint32_t res = old_q == m ? 0 : v + v, carry = old_q == m ? 0 : res < v, q = top ^ carry ^ m;
    cpu->r[n] = res;
    cpu->sr = (cpu->sr & ~SH_SR_Q) | q << 8;
    cpu->t = q == m;
}
static inline void sat_macw(ShCpu* cpu, uint32_t a, uint32_t b)
{
    const int32_t p = (int32_t)(int16_t)a * (int16_t)b;
    if (cpu->sr & SH_SR_S)
    {
        const int64_t sum = (int64_t)(int32_t)cpu->macl + p;
        if (sum > INT32_MAX || sum < INT32_MIN)
        {
            cpu->mach |= 1;
            cpu->macl = p < 0 ? 0x80000000u : 0x7FFFFFFFu;
        }
        else
            cpu->macl = (uint32_t)sum;
        return;
    }
    const uint64_t sum = (((uint64_t)cpu->mach << 32) | cpu->macl) + (uint64_t)(int64_t)p;
    cpu->macl = (uint32_t)sum;
    cpu->mach = (uint32_t)(sum >> 32);
}
#endif
