// SPDX-License-Identifier: GPL-3.0-or-later
// Calls, jump tables, function pointers, recursion, longjmp: what the translator has to find and get right.
#include "start.h"

static u64 seed = 88172645463325252ul;
static u64 random_number(void)
{
    seed ^= seed << 13;
    seed ^= seed >> 7;
    return seed ^= seed << 17;
}

// ---- a small machine whose instructions are picked by a switch (a jump table)
__attribute__((noinline)) static u64 machine(const u8* code, int length, u64 v)
{
    for (int k = 0; k < length; k++)
        switch (code[k])
        {
        case 0: v += k; break;
        case 1: v = v << 7 | v >> 57; break;
        case 2: v *= 0x9E3779B97F4A7C15ul; break;
        case 3: v ^= v >> 31; break;
        case 4: v = ~v; break;
        case 5: v -= 0x1234567890ul; break;
        case 6: v = (u64)(s64)(s32)v; break;
        case 7: if (v & 1) k++; break;
        case 8: v /= 3; break;
        case 9: v = (u64)((s64)v % 1000003); break;
        case 12: v += (u8)(v >> 8); break;
        case 13: v += (u64)__builtin_clzl(v | 1) << 40; break;
        default: v ^= code[k]; break;
        }
    return v;
}

// ---- functions nobody names, only a table does
typedef u64 (*Work)(u64, u64);
static u64 add(u64 a, u64 b) { return a + b; }
static u64 spread(u64 a, u64 b) { return (a & 0xFFFFFFFF) * (b & 0xFFFFFFFF); }
static u64 high(u64 a, u64 b) { return (u64)(((unsigned __int128)a * b) >> 64); }
static u64 least(u64 a, u64 b) { return (s64)a < (s64)b ? a : b; }
static u64 turned(u64 a, u64 b) { return a << (b & 63) | a >> (-b & 63); }
static Work const works[] = { add, spread, high, least, turned };

static void swap(u32* a, u32* b)
{
    const u32 t = *a;
    *a = *b;
    *b = t;
}
static void sort(u32* v, int n, int (*before)(u32, u32))
{
    if (n < 2) return;
    int last = 0;
    swap(&v[0], &v[n / 2]);
    for (int k = 1; k < n; k++)
        if (before(v[k], v[0])) swap(&v[++last], &v[k]);
    swap(&v[0], &v[last]);
    sort(v, last, before);
    sort(v + last + 1, n - last - 1, before);
}
static int up(u32 a, u32 b) { return a < b; }
static int down(u32 a, u32 b) { return (s32)a > (s32)b; }

// ---- jumping out of many calls at once
static void* place[5];
__attribute__((noinline)) static void deep(int n)
{
    if (n == 0) __builtin_longjmp(place, 1);
    deep(n - 1);
    seed++; // never gets here
}
__attribute__((noinline)) static int out_of_it(int n)
{
    if (__builtin_setjmp(place)) return 7;
    deep(n);
    return 8;
}

static int test(void)
{
    static u8 code[4096];
    static u32 numbers[2000];
    for (int k = 0; k < 4096; k++) code[k] = (u8)(random_number() >> 20) % 16;
    u64 v = 1;
    for (int k = 0; k < 50; k++) v = machine(code + k, 4000, v);
    say_number("machine", v);

    for (int k = 0; k < 5000; k++) v = works[random_number() % 5](v, random_number());
    say_number("pointers", v);

    for (int turn = 0; turn < 2; turn++)
    {
        for (int k = 0; k < 2000; k++) numbers[k] = (u32)random_number();
        sort(numbers, 2000, turn ? down : up);
        u64 sum = 0;
        for (int k = 0; k < 2000; k++) sum = sum * 31 + numbers[k];
        say_number("sorted", sum);
    }
    say_number("longjmp", (u64)out_of_it(20));
    say_number("afterwards", random_number());
    return 42;
}
