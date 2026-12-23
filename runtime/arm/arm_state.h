/* SPDX-License-Identifier: GPL-3.0-or-later */
/* arm_state.h: an ARM processor's state as recompiled code sees it, and the register and flag macros
 * of tools/arm/semantics.py for it.
 *
 * Generated code gets a pointer `c` to the state, never a global: a console can have two ARM
 * processors, and a program can hold several consoles. A console whose state looks different (the
 * Advance uses its emulator's own) defines the macros itself and leaves this file out.
 *
 * The flags are bytes of their own (0 or 1): setting one is then a plain store, and the compiler
 * drops the stores nobody reads.
 */
#ifndef RECOMP_ARM_STATE_H
#define RECOMP_ARM_STATE_H

#include <stdint.h>

typedef struct ArmCtx
{
    uint32_t r[16];         /* r[15] is only up to date where a function is left */
    uint8_t n, z, c, v;     /* negative, zero, carry, overflow */
    uint8_t q;              /* ARMv5TE: something saturated (stays until the program clears it) */
    uint8_t ge;             /* ARMv6: one bit per byte lane */
    uint8_t leave;          /* set by the runtime: every compiled function returns at its next look (arm_functions.h) */
    uint8_t reserved;
    uint32_t fpscr;         /* VFP: modes and flags */
    uint32_t s[64];         /* VFP registers (s0-s31; d16-d31 on processors that have them) */
    int32_t ticks;          /* what this processor may still do before others get their turn */
    const struct ArmCode* code;     /* the recompiled functions (arm_functions.h) */
    void* console;          /* whatever the console hangs on it */
} ArmCtx;

#define ARM_R(i) (c->r[i])
#define ARM_N (c->n)
#define ARM_Z (c->z)
#define ARM_C (c->c)
#define ARM_V (c->v)
#define ARM_SET_Q() ((void)(c->q = 1))
#define ARM_Q (c->q)
#define ARM_GE (c->ge)
#define ARM_FPSCR (c->fpscr)        /* writing it: ARM_SET_FPSCR in arm_vfp_host.h */
#define ARM_S(i) (c->s[i])
#define ARM_D(i) ((uint64_t)c->s[2 * (i) + 1] << 32 | c->s[2 * (i)])
#define ARM_SET_D(i, value) arm_set_double(c, (i), (value))
/* the flags as the processor keeps them in one word: N Z C V Q in bits 31-27, GE in 19-16 */
#define ARM_CPSR() arm_cpsr_word(c)
#define ARM_SET_CPSR(value, mask) arm_set_cpsr_word(c, (value), (mask))

/* a double is two words of s[], the low one first */
static inline void arm_set_double(ArmCtx* c, uint32_t i, uint64_t value)
{
    c->s[2 * i] = (uint32_t)value;
    c->s[2 * i + 1] = (uint32_t)(value >> 32);
}

static inline uint32_t arm_cpsr_word(const ArmCtx* c)
{
    /* the rest reads as user mode, ARM state */
    return (uint32_t)c->n << 31 | (uint32_t)c->z << 30 | (uint32_t)c->c << 29 | (uint32_t)c->v << 28 | (uint32_t)c->q << 27 |
           (uint32_t)c->ge << 16 | 0x10u;
}
static inline void arm_set_cpsr_word(ArmCtx* c, uint32_t value, uint32_t mask)
{
    if (mask & 0xFF000000u)
    {
        c->n = (uint8_t)(value >> 31);
        c->z = (uint8_t)(value >> 30 & 1u);
        c->c = (uint8_t)(value >> 29 & 1u);
        c->v = (uint8_t)(value >> 28 & 1u);
        c->q = (uint8_t)(value >> 27 & 1u);
    }
    if (mask & 0x00FF0000u) c->ge = (uint8_t)(value >> 16 & 15u);
}

#endif
