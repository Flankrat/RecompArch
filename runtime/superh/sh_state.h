// SPDX-License-Identifier: GPL-3.0-or-later
// sh_state.h: a SuperH processor's registers, and every name the shared instruction code uses to
// reach the console around it. SH-2 (Saturn) and SH-4 (Dreamcast); plain C, also valid C++.
//
// How a console uses it: its own header (its "bus") defines the SH_... hooks it needs and then
// includes this file; whatever it leaves out gets the default below. The interpreter
// (sh2_interp.inc, sh4_interp.inc) and the recompiled game code (tools/superh/cgen.py) contain only
// these names, so they are the same for every console and every base emulator.
//
// MUST be defined by the console:
//   SH_RD8/16/32(cpu, addr)          a read; the value zero-extended, in host order
//   SH_WR8/16/32(cpu, addr, value)   a write (only the low 8/16/32 bits count)
//   SH_FETCH(cpu, addr)              the opcode at addr (interpreter only)
// The addresses are the program's own, all 32 bits: the top bits choose cached or uncached memory.
//
// MAY be defined (see the defaults below for what happens otherwise): SH_FAULTS, SH_AT, SH_FETCH_LINE,
// SH_COST, SH_PLAIN, SH_TIME_UP, SH_TAS, SH_SLEEP, SH_TRAPA, SH_ILLEGAL, SH_SR_WRITTEN, SH_FPSCR_WRITTEN, SH_FPSCR_READ, SH_FPU_OFF, SH_PREF,
// SH_OCB, SH_LDTLB, SH_FSRRA, SH_FSCA, and the register names SH_R ... SH_XF for a console that
// keeps its base emulator's own register struct.
#pragma once
#include <stdint.h>
#include <string.h>

// The registers. Always reached through a pointer, never a global: a Saturn has two of these, and
// two consoles can run in one program for link play.
typedef struct ShCpu
{
    uint32_t r[16];
    uint32_t pc, pr, gbr, vbr, mach, macl;
    uint32_t sr;      // without its T bit ...
    uint32_t t;       // ... which lives here, always 0 or 1: nearly every branch uses it, and on its
                      // own the compiler can keep it in a register or drop it
    int32_t cycles;   // counts down; the console sets it and stops the CPU when it is below zero
    uint32_t fault;   // set by the bus when an access can't be done (SH_FAULTS)
    void* user;       // the console's own data
    // SH-4 only from here on
    uint32_t rbank[8];               // R0-R7 of the register bank that isn't in use
    uint32_t ssr, spc, sgr, dbr;
    uint32_t fpscr, fpul;
    uint32_t fr[16], xf[16];         // the FP bank in use, and the other one, as raw bits
} ShCpu;

// SR and FPSCR bits
#define SH_SR_S 0x00000002u
#define SH_SR_IMASK 0x000000F0u
#define SH_SR_Q 0x00000100u
#define SH_SR_M 0x00000200u
#define SH_SR_FD 0x00008000u
#define SH_SR_BL 0x10000000u
#define SH_SR_RB 0x20000000u
#define SH_SR_MD 0x40000000u
#define SH2_SR_MASK 0x000003F2u     // the bits that exist, T left out
#define SH4_SR_MASK 0x700083F2u
#define SH_FPSCR_MASK 0x003FFFFFu
#define SH_FPSCR_FR 0x00200000u
#define SH_FPSCR_SZ 0x00100000u
#define SH_FPSCR_PR 0x00080000u
#define SH_FPSCR_DN 0x00040000u

#define SH_UNLIKELY(x) __builtin_expect(!!(x), 0)

// ---- registers by name
#ifndef SH_R
#define SH_R(n) (cpu->r[n])
#define SH_RB(n) (cpu->rbank[n])
#define SH_T (cpu->t)
#define SH_SR (cpu->sr)
#define SH_GBR (cpu->gbr)
#define SH_VBR (cpu->vbr)
#define SH_PR (cpu->pr)
#define SH_MACH (cpu->mach)
#define SH_MACL (cpu->macl)
#define SH_SSR (cpu->ssr)
#define SH_SPC (cpu->spc)
#define SH_SGR (cpu->sgr)
#define SH_DBR (cpu->dbr)
#define SH_FPSCR (cpu->fpscr)
#define SH_FPUL (cpu->fpul)
#define SH_FR(n) (cpu->fr[n])
#define SH_XF(n) (cpu->xf[n])
#endif

// ---- hooks, with their defaults
#ifndef SH_FAULTS
#define SH_FAULTS 0                  // 1: the bus may set cpu->fault (address errors, TLB misses)
#endif
#ifndef SH_AT
#define SH_AT(cpu, pc, in_slot) ((void)0)   // before each instruction that reaches memory: where we are
#endif
#ifndef SH_FETCH_LINE
#define SH_FETCH_LINE(cpu, a) ((void)0)     // recompiled code enters an instruction cache line
#endif
#ifndef SH_COST
#define SH_COST(cpu, n) ((void)((cpu)->cycles -= (n)))
#endif
#ifndef SH_TAS                       // TAS.B: the old byte; sets its bit 7. One locked bus access.
#define SH_TAS(cpu, a) sh_tas_plain(cpu, a)
#endif
#ifndef SH_SLEEP
#define SH_SLEEP(cpu) ((void)((cpu)->cycles = 0))
#endif
#ifndef SH_ILLEGAL                   // an opcode this version doesn't have, or a branch in a slot
#define SH_ILLEGAL(cpu, op, pc, in_slot) ((void)((cpu)->fault = 1))
#endif
#ifndef SH_SR_WRITTEN                // SR has a new value: an interrupt may be allowed now
#define SH_SR_WRITTEN(cpu) ((void)0)
#endif
#ifndef SH_FPSCR_WRITTEN             // the host's rounding and denormal modes must follow (sh_fpu.h)
#define SH_FPSCR_WRITTEN(cpu) ((void)0)
#endif
#ifndef SH_FPSCR_READ                // the program reads FPSCR: its flags may still be with the host (sh_fpu.h)
#define SH_FPSCR_READ(cpu) ((void)0)
#endif
#ifndef SH_FPU_OFF                   // an FPU instruction while SR.FD is set
#define SH_FPU_OFF(cpu, pc, in_slot) ((void)((cpu)->fault = 1))
#endif
#ifndef SH_PREF                      // PREF: sends a store queue when the address says so
#define SH_PREF(cpu, a) ((void)(a))
#endif
#ifndef SH_OCB
#define SH_OCB(cpu, kind, a) ((void)(a))
#endif
#ifndef SH_LDTLB
#define SH_LDTLB(cpu) ((void)0)
#endif
#define SH_OCBI 0
#define SH_OCBP 1
#define SH_OCBWB 2

// Memory accesses as the instruction bodies make them: with SH_FAULTS on, one that failed ends the
// instruction before it has changed any register, so it can be started again afterwards.
// (SH_ABORT is defined by the code around the bodies: the interpreter and the recompiled functions.)
#if SH_FAULTS
#define SH_CHECKED(x) (__extension__({ uint32_t v_ = (x); if (SH_UNLIKELY(cpu->fault)) SH_ABORT; v_; }))
#define SH_CHECKED_WR(x) do { x; if (SH_UNLIKELY(cpu->fault)) SH_ABORT; } while (0)
#else
#define SH_CHECKED(x) (x)
#define SH_CHECKED_WR(x) x
#endif
#define SH_LOAD8(a) SH_CHECKED(SH_RD8(cpu, a))
#define SH_LOAD16(a) SH_CHECKED(SH_RD16(cpu, a))
#define SH_LOAD32(a) SH_CHECKED(SH_RD32(cpu, a))
#define SH_LOADTAS(a) SH_CHECKED(SH_TAS(cpu, a))
#define SH_STORE8(a, v) SH_CHECKED_WR(SH_WR8(cpu, a, v))
#define SH_STORE16(a, v) SH_CHECKED_WR(SH_WR16(cpu, a, v))
#define SH_STORE32(a, v) SH_CHECKED_WR(SH_WR32(cpu, a, v))

// Recompiled code whose time is exact (cgen.py, cost='exact') has charged a whole block at its start. An
// access outside plain memory may ask what time it is, or change how much is left (an interrupt that is
// allowed now, a timer that is set): it first gets the time of the instructions behind it (sh_left) back,
// and pc (sh_at), so that the console sees what it would see from the interpreter. Behind the instruction
// the code looks whether the rest of the block still fits, and leaves if not.
#ifndef SH_PLAIN
#define SH_PLAIN(cpu, a) 0           // 1: an access there can do nothing of that kind
#endif
#ifndef SH_TIME_UP
#define SH_TIME_UP(cpu) ((void)0)    // such code leaves only because the rest doesn't fit: the interpreter's turn
#endif
#define SH_LOOK(a) (__extension__({ const uint32_t a_ = (a); \
    if (!SH_PLAIN(cpu, a_) && !sh_looked) { sh_looked = 1; cpu->cycles += sh_left; cpu->pc = sh_at; } a_; }))
#define SH_LOOK_LOAD8(a) SH_LOAD8(SH_LOOK(a))
#define SH_LOOK_LOAD16(a) SH_LOAD16(SH_LOOK(a))
#define SH_LOOK_LOAD32(a) SH_LOAD32(SH_LOOK(a))
#define SH_LOOK_LOADTAS(a) SH_LOADTAS(SH_LOOK(a))
#define SH_LOOK_STORE8(a, v) SH_STORE8(SH_LOOK(a), v)
#define SH_LOOK_STORE16(a, v) SH_STORE16(SH_LOOK(a), v)
#define SH_LOOK_STORE32(a, v) SH_STORE32(SH_LOOK(a), v)
#define SH_LOOK_PREF(cpu, a) SH_PREF(cpu, SH_LOOK(a))

// How recompiled code leaves: a call or a jump out of the function sets pc and returns to the
// console's dispatcher. A console may define SH_CALL to run the called function directly.
#ifndef SH_CALL
#define SH_CALL(cpu, target, return_pc) do { (cpu)->pc = (target); return; } while (0)
#endif

// What the recompiler writes for each piece of code: where it was, a hash of its bytes (two
// overlays can share an address), and the function. It runs from cpu->pc until it leaves.
typedef struct ShCode
{
    uint32_t start, end;             // guest addresses, end not included: everything the piece was made
                                     // from lies there (its first instruction may be further up: entries)
    uint64_t hash;                   // sh_code_hash of the bytes in between
    void (*run)(ShCpu* cpu);
    const uint32_t* entries;         // every address run() can start from. Look pieces up by these:
    uint32_t entry_count;            // the ranges above can overlap (functions share literal pools)
} ShCode;
static inline uint64_t sh_code_hash(const uint8_t* p, uint32_t size)   // FNV-1a, 64 bits
{
    uint64_t h = 0xCBF29CE484222325ull;
    for (uint32_t i = 0; i < size; i++) h = (h ^ p[i]) * 0x100000001B3ull;
    return h;
}

static inline uint32_t sh_sx8(uint32_t v) { return (uint32_t)(int32_t)(int8_t)(uint8_t)v; }
static inline uint32_t sh_sx12(uint32_t v) { return ((v & 0xFFF) ^ 0x800) - 0x800; }
static inline uint32_t sh_sx16(uint32_t v) { return (uint32_t)(int32_t)(int16_t)(uint16_t)v; }

static inline uint32_t sh_tas_plain(ShCpu* cpu, uint32_t a)
{
    uint32_t v = SH_RD8(cpu, a);
    if (SH_FAULTS && cpu->fault) return v;
    SH_WR8(cpu, a, v | 0x80);
    return v;
}

// SR as the program sees it, and writing it. SH-4: R0-R7 come from bank 1 only in privileged mode
// with RB set; the bank in use is always in r[], so a change swaps the two.
static inline uint32_t sh_get_sr(const ShCpu* cpu) { return SH_SR | SH_T; }

static inline void sh2_set_sr(ShCpu* cpu, uint32_t v)
{
    SH_SR = v & SH2_SR_MASK;
    SH_T = v & 1;
    SH_SR_WRITTEN(cpu);
}

static inline int sh4_bank1(uint32_t sr) { return (sr & (SH_SR_MD | SH_SR_RB)) == (SH_SR_MD | SH_SR_RB); }

static inline void sh4_set_sr(ShCpu* cpu, uint32_t v)
{
    if (sh4_bank1(SH_SR) != sh4_bank1(v))
        for (int i = 0; i < 8; i++)
        {
            uint32_t x = SH_R(i);
            SH_R(i) = SH_RB(i);
            SH_RB(i) = x;
        }
    SH_SR = v & SH4_SR_MASK;
    SH_T = v & 1;
    SH_SR_WRITTEN(cpu);
}

static inline uint32_t sh4_get_fpscr(ShCpu* cpu)
{
    SH_FPSCR_READ(cpu);
    return SH_FPSCR;
}
// FRCHG and FSCHG: one bit turns, and nothing the host has to know about
static inline void sh4_flip_fpscr(ShCpu* cpu, uint32_t bit)
{
    if (bit & SH_FPSCR_FR)
        for (int i = 0; i < 16; i++)
        {
            uint32_t x = SH_FR(i);
            SH_FR(i) = SH_XF(i);
            SH_XF(i) = x;
        }
    SH_FPSCR ^= bit;
}
static inline void sh4_set_fpscr(ShCpu* cpu, uint32_t v)
{
    v &= SH_FPSCR_MASK;
    sh4_flip_fpscr(cpu, (SH_FPSCR ^ v) & SH_FPSCR_FR);
    SH_FPSCR = v;
    SH_FPSCR_WRITTEN(cpu);
}

// SH-4: into an exception, interrupt or TRAPA handler. The console sets its cause register
// (EXPEVT, INTEVT, TRA) itself. offset: 0x100 general, 0x400 TLB miss, 0x600 interrupt.
static inline void sh4_enter_exception(ShCpu* cpu, uint32_t return_pc, uint32_t offset)
{
    SH_SPC = return_pc;
    SH_SSR = sh_get_sr(cpu);
    SH_SGR = SH_R(15);
    sh4_set_sr(cpu, sh_get_sr(cpu) | SH_SR_MD | SH_SR_RB | SH_SR_BL);
    cpu->pc = SH_VBR + offset;
}

// SH-2: the same with a vector number; SR and PC go on the stack
static inline void sh2_enter_exception(ShCpu* cpu, uint32_t return_pc, uint32_t vector)
{
    SH_R(15) -= 4;
    SH_WR32(cpu, SH_R(15), sh_get_sr(cpu));
    SH_R(15) -= 4;
    SH_WR32(cpu, SH_R(15), return_pc);
    cpu->pc = SH_RD32(cpu, SH_VBR + vector * 4);
}

#ifndef SH_TRAPA                     // both versions' own way in: the guest's handler
#define SH2_TRAPA(cpu, imm, next_pc) sh2_enter_exception(cpu, next_pc, imm)
#define SH4_TRAPA(cpu, imm, next_pc) ((void)(imm), sh4_enter_exception(cpu, next_pc, 0x100))
#else
#define SH2_TRAPA SH_TRAPA
#define SH4_TRAPA SH_TRAPA
#endif

// ---- the longer instructions
static inline void sh_div0(ShCpu* cpu, uint32_t q, uint32_t m)
{
    SH_SR = (SH_SR & ~(SH_SR_Q | SH_SR_M)) | (q ? SH_SR_Q : 0) | (m ? SH_SR_M : 0);
}

// DIV1: one step of a division. Shifts Rn left with T coming in, then subtracts Rm when Q and M
// were equal and adds it otherwise; Q becomes the sign of the 33-bit result, T says "Q equals M".
static inline void sh_div1(ShCpu* cpu, uint32_t n, uint32_t m)
{
    uint32_t old_q = (SH_SR >> 8) & 1, mm = (SH_SR >> 9) & 1;
    uint32_t top = SH_R(n) >> 31, divisor = SH_R(m);
    uint32_t v = (SH_R(n) << 1) | SH_T, res, carry;
    if (old_q == mm)
    {
        res = v - divisor;
        carry = res > v;
    }
    else
    {
        res = v + divisor;
        carry = res < v;
    }
    SH_R(n) = res;
    uint32_t q = top ^ carry ^ mm;
    SH_SR = (SH_SR & ~SH_SR_Q) | (q << 8);
    SH_T = q == mm;
}

// MAC.W: adds a 16x16 product. S set: MACL alone, held at the 32-bit limits; bit 0 of MACH is then
// set to say it happened.
static inline void sh_macw(ShCpu* cpu, uint32_t a, uint32_t b)
{
    int64_t p = (int64_t)((int32_t)sh_sx16(a) * (int32_t)sh_sx16(b));
    if (SH_SR & SH_SR_S)
    {
        int64_t v = (int64_t)(int32_t)SH_MACL + p;
        if (v > INT32_MAX || v < INT32_MIN)
        {
            v = v < 0 ? INT32_MIN : INT32_MAX;
            SH_MACH |= 1;
        }
        SH_MACL = (uint32_t)v;
        return;
    }
    uint64_t v = (((uint64_t)SH_MACH << 32) | SH_MACL) + (uint64_t)p;
    SH_MACH = (uint32_t)(v >> 32);
    SH_MACL = (uint32_t)v;
}

// MAC.L: adds a 32x32 product. S set: 48-bit limits, MACH's upper half is only the sign.
static inline void sh_macl(ShCpu* cpu, uint32_t a, uint32_t b)
{
    int64_t p = (int64_t)(int32_t)a * (int32_t)b;
    uint64_t v = ((uint64_t)SH_MACH << 32) | SH_MACL;
    if (SH_SR & SH_SR_S)
    {
        const int64_t top = 0x00007FFFFFFFFFFFll, bottom = -top - 1;
        int64_t acc = (int64_t)(v << 16) >> 16;   // the 48 bits that count, sign-extended
        acc += p;                                 // (|p| <= 2^62: can't overflow 64 bits)
        v = (uint64_t)(acc > top ? top : acc < bottom ? bottom : acc);
    }
    else
        v += (uint64_t)p;
    SH_MACH = (uint32_t)(v >> 32);
    SH_MACL = (uint32_t)v;
}

// SHAD, SHLD (SH-4): shift left by a positive Rm, right by a negative one; -32 empties the register
static inline uint32_t sh_shad(uint32_t v, uint32_t by)
{
    if (!(by & 0x80000000u)) return v << (by & 31);
    uint32_t k = (0u - by) & 31;
    return (uint32_t)((int32_t)v >> (k ? k : 31));
}
static inline uint32_t sh_shld(uint32_t v, uint32_t by)
{
    if (!(by & 0x80000000u)) return v << (by & 31);
    uint32_t k = (0u - by) & 31;
    return k ? v >> k : 0;
}
