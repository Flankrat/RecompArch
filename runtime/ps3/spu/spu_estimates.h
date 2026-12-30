// SPDX-License-Identifier: GPL-3.0-or-later
// The SPU's two estimates (1/x and 1/sqrt|x|), for frest and frsqest in spu_ops_float.h: the public instruction set document (v1.2,
// pp.215-218) gives the layout and how good they are, not the chip's table. The table here is our own, calculated: a straight line for
// each 32nd part of a power of two, at most 1/4096 beside the true value. After the one step of Newton's method the document recommends, the result is as good as the console's; the estimates themselves
// aren't the console's to the bit ("unsettled": what a program that uses them unrefined would see).
//
// Only +, -, *, / and the square root of doubles are used, which are the same on every PC.
#pragma once

#include "spu_state.h"

#include <cmath>

namespace ps3::spu
{
namespace detail
{
// The estimate as a register holds it, without sign and exponent: 13 bits of a value from 1 to 2, 10 bits of how fast it falls, in 1/8192ths.
// f falls from 2 at the most; it is wanted from x_at on, for one 32nd part of x_wide
template <typename F> std::uint32_t Line(F f, double x_at, double x_wide, unsigned part)
{
    // between the ends of this part a straight line, moved by half of how far it is off in the middle. The line is given from y = 0, and y
    // counts the lower 19 bits of the fraction: in the odd parts it begins at a half
    const double a = x_at + x_wide * part / 32, b = x_at + x_wide * (part + 1) / 32;
    const double fa = f(a), fb = f(b), off = ((fa + fb) / 2 - f((a + b) / 2)) / 2;
    const double fall = (fa - fb) * 2; // for y from 0 to 1, two parts
    const double at = fa - off + (part & 1 ? fall / 2 : 0);
    std::uint32_t base = std::uint32_t(at * 8192 + 0.5), step = std::uint32_t(fall * 8192 + 0.5);
    if (base > 16383) base = 16383;
    if (step > 1023) step = 1023;
    return (base & 8191) << 10 | step;
}
inline std::uint32_t Reciprocal(std::uint32_t x)
{
    const int exponent = int(x >> 23 & 255);
    if (exponent == 0) return (x & 0x80000000) | 0x7FFFFFFF;
    const int e = 253 - exponent; // 1 / (1.f * 2^n) = (2 / 1.f) * 2^(-n - 1)
    if (e <= 0) return 0;
    return (x & 0x80000000) | std::uint32_t(e) << 23 | Line([](double v) { return 2 / v; }, 1, 1, x >> 18 & 31);
}
inline std::uint32_t ReciprocalRoot(std::uint32_t x)
{
    const int exponent = int(x >> 23 & 255);
    if (exponent == 0) return 0x7FFFFFFF;
    const int n = exponent - 127, half = n >> 1; // (rounded down)
    const double from = n & 1 ? 2 : 1;           // the number is v * 4^half, v from 1 to 4
    return std::uint32_t(126 - half) << 23 | Line([](double v) { return 2 / std::sqrt(v); }, from, from, x >> 18 & 31);
}
} // namespace detail
} // namespace ps3::spu
