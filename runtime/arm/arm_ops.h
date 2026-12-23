/* SPDX-License-Identifier: GPL-3.0-or-later */
/* arm_ops.h: the arithmetic of ordinary ARM and Thumb instructions, as inline functions on plain
 * numbers: no processor state, no memory, no globals. The C that tools/arm/semantics.py writes calls
 * them. C and C++. Written from the ARM Architecture Reference Manual.
 */
#ifndef RECOMP_ARM_OPS_H
#define RECOMP_ARM_OPS_H

#include <stdint.h>

/* Rotated right by 0 to 31 */
static inline uint32_t arm_turn(uint32_t v, uint32_t by) { return v >> (by & 31u) | v << ((32u - by) & 31u); }

/* Shifts by the low byte of a register (0 to 255). *carry goes in as the C flag and comes out as the
 * last bit shifted out; by 0 neither the value nor the carry changes. */
static inline uint32_t arm_lsl(uint32_t v, uint32_t by, uint32_t* carry)
{
    if (by == 0) return v;
    *carry = by <= 32 ? v >> (32 - by) & 1u : 0u;
    return by < 32 ? v << by : 0u;
}
static inline uint32_t arm_lsr(uint32_t v, uint32_t by, uint32_t* carry)
{
    if (by == 0) return v;
    *carry = by <= 32 ? v >> (by - 1) & 1u : 0u;
    return by < 32 ? v >> by : 0u;
}
static inline uint32_t arm_asr(uint32_t v, uint32_t by, uint32_t* carry)
{
    if (by == 0) return v;
    if (by > 31) by = 32;
    *carry = v >> (by - 1) & 1u;
    return (uint32_t)((int32_t)v >> (by < 32 ? by : 31));
}
static inline uint32_t arm_ror(uint32_t v, uint32_t by, uint32_t* carry)
{
    if (by == 0) return v;
    v = arm_turn(v, by);
    *carry = v >> 31;
    return v;
}

/* ARMv4T's LDRSH: the signed halfword, or at an odd address (where `turned`, the halfword turned by 8
 * bits, has the odd byte lowest) that byte, signed */
static inline uint32_t arm_signed_half(uint32_t turned, uint32_t odd)
{
    return odd ? (uint32_t)(int32_t)(int8_t)turned : (uint32_t)(int32_t)(int16_t)turned;
}

/* a + b + carry (0 or 1) with the C and V flags. A subtraction a - b is a + ~b + 1. */
static inline uint32_t arm_add_flags(uint32_t a, uint32_t b, uint32_t carry, uint32_t* c, uint32_t* v)
{
    const uint64_t wide = (uint64_t)a + b + carry;
    const uint32_t sum = (uint32_t)wide;
    *c = (uint32_t)(wide >> 32);
    *v = (~(a ^ b) & (a ^ sum)) >> 31;
    return sum;
}

#endif
