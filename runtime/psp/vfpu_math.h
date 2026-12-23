// SPDX-License-Identifier: GPL-3.0-or-later
// The PSP vector unit's (VFPU's) own arithmetic: what its dot product, sine, logarithm, reciprocal
// and so on give, bit for bit. Everything is float BITS in a uint32_t, never a float, so a NaN
// arrives as it left. No processor state in here: plain functions on numbers, for the generated
// code (runtime/psp/vfpu_ops.h) and for tests. The arithmetic is PPSSPP's (vfpu_math.cpp).
#pragma once
#include <stdint.h>

// (the namespace keeps these apart from PPSSPP's own functions of the same names when a game's code
// and the emulator's parts are linked into one program)
#ifdef __cplusplus
inline namespace recomp_psp
{
extern "C"
{
#endif

// a[0]*b[0] + ... + a[3]*b[3], added up exactly the way the VFPU does (it isn't the IEEE sum)
uint32_t vfpu_dot(const uint32_t a[4], const uint32_t b[4]);

// Angles are in quarter turns: vfpu_sin(1.0) is exactly 1.0
uint32_t vfpu_sin(uint32_t x);
uint32_t vfpu_cos(uint32_t x);
uint32_t vfpu_asin(uint32_t x);

uint32_t vfpu_rcp(uint32_t x);    // 1 / x
uint32_t vfpu_sqrt(uint32_t x);
uint32_t vfpu_rsqrt(uint32_t x);  // 1 / sqrt(x)
uint32_t vfpu_exp2(uint32_t x);
uint32_t vfpu_rexp2(uint32_t x);  // 1 / exp2(x)
uint32_t vfpu_log2(uint32_t x);

uint32_t vfpu_h2f(uint32_t half);  // half float (low 16 bits) to float
uint32_t vfpu_f2h(uint32_t x);     // float to half float, cut off, not rounded

// The random number generator; rcx is the eight control registers RCX0-RCX7
void vrnd_init(uint32_t seed, uint32_t* rcx);
uint32_t vrnd_generate(uint32_t* rcx);

#ifdef __cplusplus
}
} // namespace recomp_psp
#endif
