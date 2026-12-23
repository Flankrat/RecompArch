// SPDX-License-Identifier: GPL-3.0-or-later
// Floating point, vectors, bytes and atomics as a compiler for the console uses them.
#include "start.h"
#include <altivec.h>

typedef union { double d; u64 u; } Bits;
static u64 bits(double d) { Bits b; b.d = d; return b.u; }

static double root_of(double v) // (the console's processor has the instruction, GCC doesn't use it by itself)
{
    __asm__("fsqrt %0,%0" : "+d"(v));
    return v;
}

// planets, for rounding errors to pile up
static double position[5][3] = { { 0, 0, 0 }, { 4.84, -1.16, -0.10 }, { 8.34, 4.12, -0.40 }, { 12.89, -15.11, -0.22 }, { 15.37, -25.91, 0.17 } };
static double speed[5][3] = { { 0, 0, 0 }, { 0.60, 2.81, -0.02 }, { -1.01, 1.82, 0.008 }, { 1.08, 0.86, -0.01 }, { 0.97, 0.59, -0.03 } };
static const double weight[5] = { 39.47, 0.03769, 0.01128, 0.00172, 0.00203 };
__attribute__((noinline)) static void step(double dt)
{
    for (int i = 0; i < 5; i++)
        for (int j = i + 1; j < 5; j++)
        {
            double d[3], square = 0;
            for (int k = 0; k < 3; k++) d[k] = position[i][k] - position[j][k], square += d[k] * d[k];
            const double root = root_of(square), pull = dt / (square * root);
            for (int k = 0; k < 3; k++) speed[i][k] -= d[k] * weight[j] * pull, speed[j][k] += d[k] * weight[i] * pull;
        }
    for (int i = 0; i < 5; i++)
        for (int k = 0; k < 3; k++) position[i][k] += dt * speed[i][k];
}

static float a[1027], b[1027], c[1027];
static u8 bytes[4099], mixed[4099];
__attribute__((noinline)) static float together(const float* x, const float* y, int n) // the compiler makes vectors of it
{
    vector float sum = vec_splats(0.0f);
    for (int k = 0; k + 4 <= n; k += 4) sum = vec_madd(vec_ld(0, x + k), vec_ld(0, y + k), sum);
    float out[4] __attribute__((aligned(16)));
    vec_st(sum, 0, out);
    return out[0] + out[1] + out[2] + out[3];
}
__attribute__((noinline)) static u32 checksum(const u8* p, int n)
{
    u32 one = 1, two = 0;
    for (int k = 0; k < n; k++) one = (one + p[k]) % 65521, two = (two + one) % 65521;
    return two << 16 | one;
}

static int test(void)
{
    for (int k = 0; k < 2000; k++) step(0.01);
    for (int i = 0; i < 5; i++) say_number("planet", bits(position[i][0]) ^ bits(position[i][1]) * 3);

    for (int k = 0; k < 1027; k++) a[k] = (float)(k * 37 % 101) / 7, b[k] = 1.0f / (float)(k + 1), c[k] = 0;
    say_number("sum", bits(together(a, b, 1024)));
    for (int k = 0; k < 1027; k++) c[k] = a[k] * b[k] + c[(k * 5) % 1027] - (float)(int)a[k];
    double all = 0;
    for (int k = 0; k < 1027; k++) all += c[k];
    say_number("floats", bits(all));
    s64 whole = 0;
    for (int k = 0; k < 1027; k++) whole = whole * 7 + (s64)(a[k] * 1e6f) + (s32)(c[k] * 100.0) + (u32)(a[k] * 1000);
    say_number("whole", (u64)whole);

    for (int k = 0; k < 4099; k++) bytes[k] = (u8)(k * k >> 3);
    const vector unsigned char order = { 3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12 };
    for (int k = 0; k + 16 < 4099; k += 16)
    {
        const u8* from = bytes + k + 3; // not on a multiple of 16
        vector unsigned char v = vec_perm(vec_ld(0, from), vec_ld(15, from), vec_lvsl(0, from));
        v = vec_adds(vec_perm(v, v, order), vec_splats((u8)k));
        vec_st(vec_sel(v, vec_sr(v, vec_splat_u8(3)), (vector unsigned char)vec_cmpgt(v, vec_splats((u8)99))), k & ~15, mixed + (-(u64)mixed & 15));
    }
    say_number("bytes", checksum(bytes, 4099));
    say_number("vectors", checksum(mixed + (-(u64)mixed & 15), 4000));

    static u32 counter;
    static u64 wide;
    for (int k = 0; k < 1000; k++) __sync_fetch_and_add(&counter, (u32)k), __sync_fetch_and_xor(&wide, (u64)k << (k & 63));
    say_number("atomic", counter ^ wide);
    say_number("compare", __sync_bool_compare_and_swap(&counter, 499500, 5) * 256 + __sync_bool_compare_and_swap(&counter, 1, 6) + counter);
    say_number("swapped", __builtin_bswap64(wide) ^ __builtin_bswap32(counter));
    return 0;
}
