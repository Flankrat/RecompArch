/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A program with the shapes games' code has, built twice by test_mips_programs.py: for the PC, and
 * for the R3000A, recompiled. Both must write the same numbers. */
#include <stdint.h>

#ifdef __mips__
#define OUT ((volatile uint32_t*)0x801F0000)
#define BIOS_STOP() __asm__ volatile("break")
#else
#include <stdio.h>
static uint32_t OUT[4096];
#endif

static uint32_t count;
static void put(uint32_t v) { OUT[1 + count++] = v; }

/* a jump table, with holes and cases that run into each other */
__attribute__((noinline)) static uint32_t step(uint32_t op, uint32_t a, uint32_t b)
{
    switch (op)
    {
    case 0: return a + b;
    case 1: return a - b;
    case 2: a ^= 0x5A5A; /* fall through */
    case 3: return a * b;
    case 4: return b ? a / b : 7;
    case 5: return b ? a % b : 9;
    case 6: return (uint32_t)((int32_t)a >> (b & 31));
    case 7: return a << (b & 31);
    case 9: return a > b ? a : b;
    case 11: return (uint32_t)((int32_t)a / 7);
    case 12: return (uint32_t)(((uint64_t)a * b) >> 32);
    case 13: return (uint32_t)(((int64_t)(int32_t)a * (int32_t)b) >> 12);
    default: return a ^ op;
    }
}

/* functions reached only through pointers in data */
static uint32_t twice(uint32_t x) { return x * 2; }
static uint32_t half(uint32_t x) { return x / 2 + 1; }
static uint32_t swap(uint32_t x) { return x >> 24 | (x >> 8 & 0xFF00) | (x << 8 & 0xFF0000) | x << 24; }
static uint32_t (*const volatile table[])(uint32_t) = { twice, half, swap };

struct __attribute__((packed)) odd { uint8_t tag; uint32_t value; uint16_t h; int8_t c; };

static uint32_t crc_table[256];
__attribute__((noinline)) static uint32_t crc(const uint8_t* p, uint32_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    while (n--) c = c >> 8 ^ crc_table[(c ^ *p++) & 255];
    return ~c;
}

__attribute__((noinline)) static uint32_t fib(uint32_t n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }

__attribute__((noinline)) static void sort(int16_t* v, int n, int (*before)(int, int))
{
    int i, j;
    for (i = 1; i < n; i++)
    {
        const int16_t x = v[i];
        for (j = i; j > 0 && before(x, v[j - 1]); j--) v[j] = v[j - 1];
        v[j] = x;
    }
}
static int up(int a, int b) { return a < b; }
static int down(int a, int b) { return a > b; }

/* fixed-point 3x3 matrix, as 3D code does it */
__attribute__((noinline)) static void turn(int32_t out[3], const int16_t m[9], const int32_t v[3])
{
    int r;
    for (r = 0; r < 3; r++)
        out[r] = (m[r * 3] * v[0] + m[r * 3 + 1] * v[1] + m[r * 3 + 2] * v[2]) >> 12;
}

static void run(void)
{
    uint32_t i, k, x = 0x12345678;
    static struct odd odds[9];
    static uint8_t bytes[300];
    static int16_t shorts[60];
    static const int16_t m[9] = { 4096, -200, 31, 200, 4000, -900, -31, 900, 4011 };
    int32_t v[3] = { 1000, -2000, 3000 };

    for (i = 0; i < 400; i++)
    {
        x = step(i % 15, x, i * 2654435761u + 3);
        if (i % 25 == 0) put(x);
    }
    for (i = 0; i < 30; i++) x = table[(x ^ i) % 3](x);
    put(x);
    for (i = 0; i < 256; i++)
    {
        uint32_t c = i;
        for (k = 0; k < 8; k++) c = c & 1 ? c >> 1 ^ 0xEDB88320u : c >> 1;
        crc_table[i] = c;
    }
    for (i = 0; i < sizeof bytes; i++) bytes[i] = (uint8_t)(x >> (i & 24)), x = x * 69069 + 1;
    put(crc(bytes, sizeof bytes));
    for (i = 0; i < 9; i++)
    {
        odds[i].tag = (uint8_t)i;
        odds[i].value = x = x * 1664525u + 1013904223u;
        odds[i].h = (uint16_t)(x >> 5);
        odds[i].c = (int8_t)(x >> 9);
    }
    for (i = 0; i < 9; i++) put(odds[8 - i].value + odds[i].h - (uint32_t)odds[i].c);
    put(crc((const uint8_t*)odds, sizeof odds));
    put(fib(17));
    for (i = 0; i < 60; i++) shorts[i] = (int16_t)(x = x * 69069 + 5) >> 2;
    sort(shorts, 60, up);
    put(crc((const uint8_t*)shorts, sizeof shorts));
    sort(shorts, 60, down);
    put(crc((const uint8_t*)shorts, sizeof shorts));
    for (i = 0; i < 50; i++) turn(v, m, v[0] & 1 ? (int32_t[]){ v[1], v[2], v[0] } : (int32_t[]){ v[0], v[1], v[2] });
    put((uint32_t)v[0]); put((uint32_t)v[1]); put((uint32_t)v[2]);
    OUT[0] = count;
}

#ifdef __mips__
void __attribute__((section(".start"))) _start(void)
{
    run();
    BIOS_STOP();
}
void* memcpy(void* d, const void* s, __SIZE_TYPE__ n)
{
    volatile uint8_t* a = d; const uint8_t* b = s;
    while (n--) *a++ = *b++;
    return d;
}
#else
int main(void)
{
    uint32_t i;
    run();
    for (i = 0; i <= count; i++) printf("%08x\n", OUT[i]);
    return 0;
}
#endif
