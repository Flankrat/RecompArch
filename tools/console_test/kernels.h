/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The work the test program does (program.c), written so that the same source also compiles for
 * the computer running the test (host_answers.c): both must give the same numbers. Plain C on
 * fixed-size types, no library. */
#ifndef RECOMPARCH_CONSOLE_TEST_KERNELS_H
#define RECOMPARCH_CONSOLE_TEST_KERNELS_H

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long long u64;
typedef int s32;
typedef long long s64;

#define KEEP __attribute__((noinline))

static u32 g_words[256];

/* shifts, xor, byte loads */
KEEP static u32 Crc32(const u8* p, u32 n, u32 crc)
{
    crc = ~crc;
    while (n--)
    {
        crc ^= *p++;
        for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1)));
    }
    return ~crc;
}

/* 64-bit arithmetic made of 32-bit instructions with carries, multiply-high, division */
KEEP static u32 Wide(u32 rounds)
{
    u64 x = 0x9E3779B97F4A7C15ull;
    s32 acc = 0;
    for (u32 i = 1; i <= rounds; i++)
    {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        x += (u64)i * 0xFFFFFFFBu;
        acc += (s32)(u32)(x >> 32) / (s32)(i * 7 + 3);
        acc ^= (s32)((u32)x % (i + 11));
    }
    return (u32)acc ^ (u32)(x >> 32) ^ (u32)x;
}

/* recursion and memory */
KEEP static void Sort(u32* a, s32 lo, s32 hi)
{
    if (lo >= hi) return;
    const u32 pivot = a[(lo + hi) / 2];
    s32 i = lo, j = hi;
    while (i <= j)
    {
        while (a[i] < pivot) i++;
        while (a[j] > pivot) j--;
        if (i <= j)
        {
            const u32 t = a[i];
            a[i++] = a[j];
            a[j--] = t;
        }
    }
    Sort(a, lo, j);
    Sort(a, i, hi);
}

/* a switch big enough for a jump table, and calls through pointers */
KEEP static u32 OpAdd(u32 a, u32 b) { return a + b; }
KEEP static u32 OpXor(u32 a, u32 b) { return a ^ (b << 3); }
KEEP static u32 OpMul(u32 a, u32 b) { return a * (b | 1); }
KEEP static u32 Branches(u32 rounds)
{
    static u32 (*const ops[3])(u32, u32) = { OpAdd, OpXor, OpMul };
    u32 v = 1;
    for (u32 i = 0; i < rounds; i++)
    {
        switch ((v >> 5) % 9)
        {
        case 0: v += 0x1234567; break;
        case 1: v = (v << 7) | (v >> 25); break;
        case 2: v ^= i * 0x01000193u; break;
        case 3: v -= 77; break;
        case 4: v = ~v; break;
        case 5: v *= 31; break;
        case 6: v ^= v >> 11; break;
        case 7: v += v << 2; break;
        default: v ^= 0xA5A5A5A5u; break;
        }
        v = ops[i % 3](v, i);
    }
    return v;
}

/* single precision: counts of a Mandelbrot set, so one wrong rounding changes the number */
KEEP static u32 Singles(void)
{
    u32 sum = 0;
    for (int py = 0; py < 24; py++)
        for (int px = 0; px < 32; px++)
        {
            const float cx = (float)px * 0.09375f - 2.2f, cy = (float)py * 0.1f - 1.17f;
            float x = 0, y = 0;
            u32 n = 0;
            while (n < 200 && x * x + y * y < 4.0f)
            {
                const float t = x * x - y * y + cx;
                y = 2.0f * x * y + cy;
                x = t;
                n++;
            }
            sum = sum * 31 + n;
        }
    return sum;
}

/* double precision, with the result's exact bits */
KEEP static u32 Doubles(u32 rounds)
{
    double a = 0.1, b = 1.7;
    for (u32 i = 1; i <= rounds; i++)
    {
        const double t = a * 1.0000001 + b / (double)(s32)i;
        b = a - t * 0.333333333333;
        a = t < 0 ? -t : t;
        if (a > 1.0e6) a *= 1.0e-6;
    }
    union { double d; u64 u; } ua = { a }, ub = { b };
    return (u32)(ua.u >> 32) ^ (u32)ua.u ^ (u32)(ub.u >> 32) ^ (u32)ub.u;
}

enum { ANSWERS = 6 };
static const char* const kAnswerNames[ANSWERS] = { "crc", "wide", "sort", "branches", "singles", "doubles" };

/* fills all answers */
static void RunKernels(u32 out[ANSWERS])
{
    u32 seed = 12345;
    for (u32 i = 0; i < 256; i++) g_words[i] = seed = seed * 1103515245u + 12345u;
    u8 text[64];
    for (u32 i = 0; i < 64; i++) text[i] = (u8)(i * 37 + 11);
    out[0] = Crc32(text, 64, 0);
    out[1] = Wide(2000);
    Sort(g_words, 0, 255);
    u32 h = 2166136261u;
    for (u32 i = 0; i < 256; i++) h = (h ^ g_words[i]) * 16777619u;
    out[2] = h;
    out[3] = Branches(5000);
    out[4] = Singles();
    out[5] = Doubles(3000);
}
#endif
