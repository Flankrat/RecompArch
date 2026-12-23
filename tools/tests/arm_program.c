// SPDX-License-Identifier: GPL-3.0-or-later
// A program for testing the ARM recompiler (test_arm_functions.py): ordinary C without a library or a
// system. arm_programs.txt holds it compiled, with the results an outside reference got.
typedef unsigned int u32; typedef int s32; typedef unsigned long long u64; typedef long long s64;
typedef unsigned char u8; typedef unsigned short u16; typedef signed char s8; typedef short s16;
#define NOINLINE __attribute__((noinline))
#ifdef __thumb__
#define ARMCODE __attribute__((target("arm")))    // 16-bit Thumb has no floating point: this also tests changing the state
#else
#define ARMCODE
#endif
static u32 seed = 1;
static u32 next(void) { seed = seed * 1664525u + 1013904223u; return seed; }
static u8 bytes[512]; static u32 words[64]; static s16 halves[64];
void* memcpy(void* d, const void* s, u32 n) { u8* a = d; const u8* b = s; while (n--) *a++ = *b++; return d; }
void* memset(void* d, int v, u32 n) { u8* a = d; while (n--) *a++ = (u8)v; return d; }

NOINLINE static u32 crc(const u8* p, u32 n)
{
    u32 c = ~0u;
    while (n--) { c ^= *p++; for (int k = 0; k < 8; k++) c = c >> 1 ^ (c & 1 ? 0xEDB88320u : 0); }
    return ~c;
}
NOINLINE static void sort(u32* a, int lo, int hi)
{
    if (lo >= hi) return;
    const u32 p = a[(lo + hi) / 2]; int i = lo, j = hi;
    while (i <= j) { while (a[i] < p) i++; while (a[j] > p) j--; if (i <= j) { u32 t = a[i]; a[i++] = a[j]; a[j--] = t; } }
    sort(a, lo, j); sort(a, i, hi);
}
typedef s32 (*Op)(s32, s32);
NOINLINE static s32 add(s32 a, s32 b) { return (s32)((u32)a + (u32)b); }
NOINLINE static s32 mul(s32 a, s32 b) { return (s32)((u32)a * (u32)b); }
NOINLINE static s32 far_apart(s32 a, s32 b) { return (s32)(a > b ? (u32)a - (u32)b : (u32)b - (u32)a); }
NOINLINE static s32 shift(s32 a, s32 b) { return (a >> (b & 31)) ^ (s32)((u32)b << (a & 31)); }
static const Op ops[] = {add, mul, far_apart, shift};
NOINLINE static s32 dense(u32 x, s32 y)
{
    switch (x)
    {
    case 0: return add(y, 7); case 1: return mul(y, 3); case 2: return add(mul(y, y), -4); case 3: return y ^ 77; case 4: return y >> 3;
    case 5: return far_apart(y, 1000); case 7: return 9; case 8: return mul(shift(y, 3), add(y, 1)); case 9: y += 5; // on into 10
    case 10: return y - 1; case 12: return ops[y & 3](y, 5); default: return -1;
    }
}
NOINLINE static s32 sparse(s32 x) { switch (x) { case -500: return 1; case 3: return 2; case 70: return 3; case 9000: return 4; case 1 << 20: return 5; } return 0; }
NOINLINE static int even(u32 n);
NOINLINE static int odd(u32 n) { return n ? even(n - 1) : 0; }
NOINLINE static int even(u32 n) { return n ? odd(n - 1) : 1; }
NOINLINE static u32 divide(u32 n, u32 d) { u32 q = 0, r = 0; for (int i = 31; i >= 0; i--) { r = r << 1 | (n >> i & 1); if (r >= d) { r -= d; q |= 1u << i; } } return q; }
ARMCODE NOINLINE static u64 wide(u64 a, u64 b) { return a * b + (a >> 7) - (b << 3) + (u64)((s64)(s32)a * (s32)b); }
NOINLINE static s32 signs(int i) { return ((s8*)bytes)[i] * halves[i & 63] + bytes[i + 1]; }
ARMCODE NOINLINE static float mix(float a, float b, float t) { return a + (b - a) * t; }
ARMCODE NOINLINE static double poly(double x) { return ((0.25 * x - 1.5) * x + 3.0) * x - 0.125; }
ARMCODE NOINLINE static u32 bits(float f) { u32 u; __builtin_memcpy(&u, &f, 4); return u; }
struct Shape { u32 (*area)(const struct Shape*); u32 w, h; };
NOINLINE static u32 box(const struct Shape* s) { return s->w * s->h; }
NOINLINE static u32 tri(const struct Shape* s) { return s->w * s->h >> 1; }
NOINLINE static u32 area(const struct Shape* s) { return s->area(s); }
struct Big { u32 a, b, c, d, e; };
NOINLINE static struct Big twist(struct Big b, u32 k) { struct Big r = {b.e + k, b.d ^ k, b.c * k, b.b - k, b.a}; return r; }
NOINLINE static u32 many(u32 a, u32 b, u32 c, u32 d, u32 e, u32 f, u32 g) { return a + 2 * b + 3 * c + 5 * d + 7 * e + 11 * f + 13 * g; }

ARMCODE u32 run(u32 which, u32 start)
{
    seed = start | 1; u32 h = 0;
    switch (which)
    {
    case 0: for (int i = 0; i < 500; i++) bytes[i] = (u8)(next() >> 13); return crc(bytes, 500);
    case 1: for (int i = 0; i < 64; i++) words[i] = next(); sort(words, 0, 63); for (int i = 0; i < 64; i++) h = h * 31 + words[i]; return h;
    case 2: for (u32 i = 0; i < 100; i++) h = h * 33 + (u32)dense(i % 15, (s32)next() >> 9); return h;
    case 3: for (int i = 0; i < 100; i++) h = h * 33 + (u32)ops[next() >> 30]((s32)next(), (s32)next()); return h;
    case 4: return (u32)even(next() >> 22) * 2 + (u32)sparse(9000) + 16 * (u32)sparse(-500) + 256 * (u32)sparse((s32)(start & 127));
    case 5: for (int i = 0; i < 20; i++) h ^= divide(next(), (next() >> 17) + 1) + (u32)i; return h;
    case 6: { u64 v = 0; for (int i = 0; i < 50; i++) v ^= wide((u64)next() << 32 | next(), (u64)next() << 32 | next()); return (u32)v ^ (u32)(v >> 32); }
    case 7: for (int i = 0; i < 64; i++) { halves[i] = (s16)(next() >> 16); bytes[i] = (u8)(next() >> 24); } for (int i = 0; i < 63; i++) h = h * 7 + (u32)signs(i); return h;
    case 8: { float f = 1.0f; for (int i = 0; i < 100; i++) { f = mix(f, (float)(s32)(next() >> 8) / 1024.0f, 0.375f); h = h * 5 + bits(f); if (f > 9000.0f) h++; } return h + (u32)(s32)f; }
    case 9: { double d = 0.5; for (int i = 0; i < 60; i++) { d = poly(d * 0.125); if (d < -3.0) d = -d; h = h * 3 + (u32)(s32)(d * 65536.0); } return h; }
    case 10: { struct Shape s[2] = {{box, next() >> 20, 9}, {tri, next() >> 20, 10}}; for (int i = 0; i < 10; i++) { h += area(&s[i & 1]); s[i & 1].w += 3; } return h; }
    case 11: { struct Big b = {next(), next(), next(), next(), next()}; for (u32 i = 1; i < 30; i++) b = twist(b, i); return b.a ^ b.b ^ b.c ^ b.d ^ b.e ^ many(1, 2, 3, b.a, b.b, b.c, 7); }
    }
    return 0xFFFFFFFFu;
}
