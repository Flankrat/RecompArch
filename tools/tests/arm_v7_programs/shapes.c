/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A program for test_arm_v7_programs.py: it runs as recompiled ARM code and as the PC's own, and both
 * must give the same numbers. Written to make a compiler use every way code can be shaped: switches
 * (as tables and as jumps), loops, recursion, calls through pointers, short conditions, wide and narrow
 * numbers, structures by value, sorting, text. No library: it has to be freestanding.
 * The order in which a call's arguments are worked out is the compiler's choice (clang: from the left, but for
 * Windows from the right): next() is never called twice in one statement. */
#include <stdint.h>

typedef uint32_t u32;
typedef uint64_t u64;
#define NOINLINE __attribute__((noinline))

void* memcpy(void* to, const void* from, __SIZE_TYPE__ n)
{
    unsigned char* a = to;
    const unsigned char* b = from;
    while (n--) { *a++ = *b++; __asm__ volatile("" ::: "memory"); }
    return to;
}
void* memset(void* to, int v, __SIZE_TYPE__ n)
{
    unsigned char* a = to;
    while (n--) { *a++ = (unsigned char)v; __asm__ volatile("" ::: "memory"); }
    return to;
}
/* the processor has no divide: the compiler calls these */
u32 __aeabi_uidiv(u32 a, u32 b);
static u32 divide(u32 a, u32 b, u32* rest)
{
    u32 q = 0, r = 0;
    for (int i = 31; i >= 0; i--)
    {
        r = r << 1 | (a >> i & 1);
        if (r >= b) r -= b, q |= 1u << i;
    }
    *rest = r;
    return q;
}

static u32 state;
static NOINLINE u32 next(void)
{
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}

static NOINLINE u32 dense(u32 op, u32 a, u32 b)
{
    switch (op)
    {
    case 0: return a + b;
    case 1: return a - b;
    case 2: return a * b;
    case 3: return a ^ (b >> 3);
    case 4: return a < b ? a : b;
    case 5: return (u32)((int32_t)a >> (b & 31));
    case 6: return a << (b & 31);
    case 7: return a >> (b & 31) | a << (-b & 31);
    case 8: return __builtin_clz(a | 1) + __builtin_ctz(b | 0x80000000u);
    case 9: return (uint16_t)a * (uint16_t)b;
    case 10: return (u32)((int16_t)a * (int16_t)(b >> 16));
    case 11: return __builtin_bswap32(a) + (uint8_t)b;
    case 12: return (a & ~0xFF0u) | ((b & 0xFF) << 4);
    case 14: return a - b * (b >> 9);
    case 15: return (a >> 5 & 0x3FF) + (b >> 11 & 7) * 1000;
    default: return ~a | b;
    }
}
static NOINLINE const char* sparse(int v)
{
    switch (v)
    {
    case -7: return "minus seven";
    case 3: return "three";
    case 100: return "hundred";
    case 1000: return "thousand";
    case 1000000: return "million";
    }
    return v < 0 ? "below" : "other";
}
/* big enough bodies for a table of halfwords */
#define STEP(n) case n: x += n * 7; x ^= x << (n & 15); y = x * 0x9E3779B1u + n; x -= y >> 5; if (x & 1) x += a[n & 7]; else a[(n + 1) & 7] ^= y; break;
static NOINLINE u32 large(u32 which, u32 x, u32* a)
{
    u32 y = 0;
    switch (which)
    {
        STEP(0) STEP(1) STEP(2) STEP(3) STEP(4) STEP(5) STEP(6) STEP(7) STEP(8) STEP(9) STEP(10) STEP(11) STEP(12) STEP(13) STEP(14) STEP(15)
        STEP(16) STEP(17) STEP(18) STEP(19) STEP(20) STEP(21) STEP(22) STEP(23) STEP(24) STEP(25) STEP(26) STEP(27) STEP(28) STEP(29)
    }
    return x + y;
}

typedef u32 (*Op)(u32, u32);
static u32 op_add(u32 a, u32 b) { return a + b; }
static u32 op_mix(u32 a, u32 b) { return (a ^ b) * 31; }
static u32 op_tail(u32 a, u32 b) { return dense(a % 14 < 13 ? 2 : 3, a, b); }
static const Op ops[] = {op_add, op_mix, op_tail};

struct Box { int16_t x, y; int8_t kind; u32 flags : 5, count : 11; u64 total; };
static NOINLINE struct Box moved(struct Box b, int dx, int dy)
{
    b.x += dx; b.y -= dy; b.kind++; b.count += 3; b.flags ^= 9; b.total += (u64)b.x * b.y;
    return b;
}
static NOINLINE u32 ackermann(u32 m, u32 n)
{
    if (!m) return n + 1;
    if (!n) return ackermann(m - 1, 1);
    return ackermann(m - 1, ackermann(m, n - 1));
}
static NOINLINE void sort(int32_t* a, int low, int high)
{
    while (low < high)
    {
        int i = low, k = high;
        const int32_t middle = a[(low + high) / 2];
        while (i <= k)
        {
            while (a[i] < middle) i++;
            while (a[k] > middle) k--;
            if (i <= k) { int32_t t = a[i]; a[i++] = a[k]; a[k--] = t; }
        }
        if (k - low < high - i) { sort(a, low, k); low = i; }
        else { sort(a, i, high); high = k; }
    }
}
static NOINLINE u64 wide(u64 a, u64 b, u32 by)
{
    u64 r = a * b + (a >> (by & 63)) - (b << (by & 31));
    if ((int64_t)r < 0) r = -r;
    return r > a ? r ^ b : r + (u64)((int64_t)a >> 7);
}
static NOINLINE float curve(float x, float y, int n)
{
    float r = 1.0f;
    for (int i = 0; i < n; i++)
    {
        r = r * x + y;
        if (r > 100.0f) r = r / 8.0f - __builtin_fabsf(y);
        else if (r < -100.0f) r = -r * 0.125f;
    }
    return r;
}
static NOINLINE double series(double x)
{
    double sum = 0, term = 1;
    for (int i = 1; i < 20; i++) sum += term, term *= x / i;
    return __builtin_sqrt(sum);
}
static NOINLINE int text_value(const char* s)
{
    int v = 0;
    for (; *s; s++) v = v * 33 + (*s >= 'a' && *s <= 'z' ? *s - 32 : *s == ' ' ? 1 : *s);
    return v;
}
static u32 bits_of(float f) { u32 v; __builtin_memcpy(&v, &f, 4); return v; }

static int32_t numbers[200];
static uint8_t bytes[257];
static float curves[64];

u32 test_main(u32 seed)
{
    u32 sum = 0, a[8];
    state = seed | 1;
#define KEEP(v) (sum = (sum << 5 | sum >> 27) + (u32)(v))
    for (int i = 0; i < 8; i++) a[i] = next();
    for (int i = 0; i < 60; i++) { const u32 x = next(), y = next(); KEEP(dense(i & 15, x, y)); }
    for (int i = 0; i < 66; i++) KEEP(large(i % 33, next(), a));
    static const int tries[] = {-7, 3, 100, 1000, 1000000, -1, 5};
    for (int i = 0; i < 7; i++) KEEP(text_value(sparse(tries[i])));
    for (int i = 0; i < 30; i++) { const u32 x = next(), y = next(); KEEP(ops[(u32)i % 3](x, y)); }
    struct Box b = {1, 2, 3, 4, 5, 6};
    for (int i = 0; i < 20; i++) b = moved(b, next() & 255, -i);
    KEEP(b.x), KEEP(b.y), KEEP(b.kind), KEEP(b.flags), KEEP(b.count), KEEP(b.total), KEEP(b.total >> 32);
    KEEP(ackermann(2, 5));
    for (int i = 0; i < 200; i++) numbers[i] = (int32_t)next();
    sort(numbers, 0, 199);
    for (int i = 0; i < 200; i++) KEEP(numbers[i]);
    for (int i = 0; i < 257; i++) bytes[i] = (uint8_t)(next() >> (i & 7));
    for (int k = 0; k < 257; k++) bytes[k] = (uint8_t)(bytes[k] + bytes[256 - k] * 3);
    for (int k = 0; k < 257; k++) KEEP(bytes[k]);
    for (int i = 0; i < 40; i++)
    {
        const u32 a_high = next(), a_low = next(), b_high = next(), b_low = next(), by = next();
        const u64 w = wide((u64)a_high << 32 | a_low, (u64)b_high << 21 | b_low, by);
        KEEP(w), KEEP(w >> 32);
    }
    for (int i = 0; i < 64; i++)
    {
        const u32 x = next(), y = next();
        curves[i] = curve((float)(int32_t)x * 0x1p-30f, (float)(y & 1023) * 0.5f, i & 15);
    }
    float most = curves[0];
    for (int i = 0; i < 64; i++)
    {
        KEEP(bits_of(curves[i]));
        if (curves[i] > most) most = curves[i];
        KEEP((int32_t)curves[i]);
    }
    KEEP(bits_of(most));
    const double e = series((double)(next() & 7) * 0.25);
    KEEP((int32_t)(e * 1000000.0)), KEEP(bits_of((float)e));
    const u32 whole = next(), part = next() >> 20 | 1;
    u32 rest;
    const u32 quotient = divide(whole, part, &rest);
    KEEP(quotient), KEEP(rest);
    return sum;
}
