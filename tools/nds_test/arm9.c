/* SPDX-License-Identifier: GPL-3.0-or-later
   The Nintendo DS test programs, main processor (make_programs.py builds them). No library, no console code: hardware registers as
   GBATEK documents them. TEST picks one. Results go to 0x02200000: "DSOK" when finished, a count, then numbers. */
typedef unsigned int u32; typedef unsigned short u16; typedef unsigned char u8; typedef unsigned long long u64;
#define R32(a) (*(volatile u32*)(a))
#define R16(a) (*(volatile u16*)(a))
#define R8(a)  (*(volatile u8*)(a))
#ifndef HOST
#define OUT ((volatile u32*)0x02200000)
#define SHARED ((volatile u32*)0x02201000)   /* what the second processor leaves */
static void done(int n) { OUT[1] = n; OUT[0] = 0x4B4F5344; }
static void vblank(void) { while (R16(0x04000006) >= 192) {} while (R16(0x04000006) < 192) {} }
#endif

#if TEST == 1
/* Arithmetic that only ARMv5TE has, chained so that one wrong bit changes the sum */
__attribute__((target("arm"), noinline)) u32 cpu_sum(u32 rounds)
{
    u32 s = 0x12345678, x = 0x9E3779B9, q; u32 pair[2] __attribute__((aligned(8)));
    asm volatile("msr cpsr_f, #0");
    for (u32 i = 0; i < rounds; i++)
    {
        u32 a = s ^ x, b = x * 0x41C64E6D + 12345, r, lo = a, hi = b;
        asm volatile("clz %0, %1" : "=r"(r) : "r"(a >> (i & 31))); s += r;
        asm volatile("qadd %0, %1, %2" : "=r"(r) : "r"(a), "r"(b)); s ^= r;
        asm volatile("qdsub %0, %1, %2" : "=r"(r) : "r"(b), "r"(a)); s += r;
        asm volatile("smlabt %0, %1, %2, %3" : "=r"(r) : "r"(a), "r"(b), "r"(s)); s ^= r;
        asm volatile("smlawb %0, %1, %2, %3" : "=r"(r) : "r"(b), "r"(a), "r"(s)); s += r;
        asm volatile("smlaltb %0, %1, %2, %3" : "+r"(lo), "+r"(hi) : "r"(a), "r"(s)); s ^= lo + hi;
        register u32 p asm("r4") = lo, t asm("r5") = hi;
        asm volatile("strd r4, r5, [%2]\n ldrd r4, r5, [%2], #0" : "+r"(p), "+r"(t) : "r"(pair) : "memory"); s += p ^ (t >> 3);
        asm volatile("mrs %0, cpsr" : "=r"(q)); s += q >> 27 & 1;
        x = x * 1664525 + 1013904223;
        s = s << 7 | s >> 25;
    }
    return s;
}
__attribute__((target("thumb"), noinline)) u32 thumb_part(u32 v) { return (v << 3) - v; }
__attribute__((target("arm"), noinline)) u32 both_states(u32 n)
{
    u32 v = 1; u32 (*volatile f)(u32) = thumb_part;
    while (n--) v = f(v) ^ n;
    return v;
}
#ifndef HOST
void program(void) { OUT[2] = cpu_sum(20000); OUT[3] = both_states(20000); done(2); for (;;) {} }
#endif
#elif TEST == 2
/* 2D: the main engine shows video memory as it is, the second one a 16-bit background; both a known pattern */
void program(void)
{
    R16(0x04000304) = 0x8203; R8(0x04000240) = 0x80; R8(0x04000242) = 0x84;   /* A: plain, C: second engine */
    for (int y = 0; y < 192; y++) for (int x = 0; x < 256; x++)
    {
        R16(0x06800000 + (y * 256 + x) * 2) = (x >> 3) | (y >> 3) << 5 | ((x ^ y) >> 3) << 10;
        R16(0x06200000 + (y * 256 + x) * 2) = 0x8000 | ((x + y) >> 4) | (31 - (x >> 3)) << 5 | (y >> 3) << 10;
    }
    R32(0x04000000) = 0x00020000;
    R32(0x04001000) = 0x00010405; R16(0x0400100C) = 0x4084;                   /* mode 5, background 2, 256x256 */
    R16(0x04001020) = 256; R16(0x04001022) = 0; R16(0x04001024) = 0; R16(0x04001026) = 256; R32(0x04001028) = 0; R32(0x0400102C) = 0;
    vblank(); vblank(); vblank(); done(0);
    for (;;) {}
}
#elif TEST == 3
/* Buttons and touch: what both processors see, copied over once a frame, and shown as the colour of each screen: the held
   buttons above (one bit each), the finger's place below */
void program(void)
{
    R16(0x04000304) = 0x8203; R32(0x04000000) = 0x00010000; R32(0x04001000) = 0x00010000;
    done(4);
    for (;;)
    {
        vblank(); u32 keys = R16(0x04000130) & 0x3FF, ext = SHARED[1], at = SHARED[2];
        OUT[2] = keys; OUT[3] = ext; OUT[4] = at & 0xFFF; OUT[5] = at >> 16;
        R16(0x05000000) = (~keys & 0x3FF) | (~ext & 3) << 10;
        R16(0x05000400) = (at >> 7 & 31) | (at >> 23 & 31) << 5 | (ext & 0x40 ? 0 : 0x4000);
    }
}
#elif TEST == 4
/* 3D: a shaded triangle in front of a flat square, no textures */
static void vtx(int x, int y, int z) { R32(0x0400048C) = (x & 0xFFFF) | (u32)y << 16; R32(0x0400048C) = z & 0xFFFF; }
void program(void)
{
    R16(0x04000304) = 0x820F; R32(0x04000000) = 0x00010108; R16(0x04000008) = 0; R16(0x04000060) = 0;
    R32(0x04000350) = 0x001F2108; R16(0x04000354) = 0x7FFF; R16(0x04000356) = 0;
    R32(0x04000580) = 0xBFFF0000;
    for (;;)
    {
        for (int m = 0; m < 3; m++) { R32(0x04000440) = m; R32(0x04000454) = 0; }
        R32(0x040004A4) = 0x001F00C0;
        R32(0x04000500) = 1; R32(0x04000480) = 0x0200;
        vtx(-0xC00, -0xC00, 0x800); vtx(0xC00, -0xC00, 0x800); vtx(0xC00, 0xC00, 0x800); vtx(-0xC00, 0xC00, 0x800);
        R32(0x04000504) = 0;
        R32(0x04000500) = 0;
        R32(0x04000480) = 0x001F; vtx(-0x800, -0x800, 0); R32(0x04000480) = 0x03E0; vtx(0x800, -0x800, 0); R32(0x04000480) = 0x7C00; vtx(0, 0x900, 0);
        R32(0x04000504) = 0; R32(0x04000540) = 0;
        vblank(); if (++OUT[2] == 4) done(1);
    }
}
#elif TEST == 5
/* Two processors in turns: 20000 questions and answers; each side checks the other's number */
void program(void)
{
    u32 bad = 0;
    while (SHARED[0] != 0x37) {}
    R32(0x04000100) = 0x00800000; R32(0x04000104) = 0x00840000;               /* two timers as one 32-bit clock */
    for (u32 i = 1; i <= 20000; i++)
    {
        SHARED[4] = i * 3; R16(0x04000180) = (i & 15) << 8;
        while ((R16(0x04000180) & 15) != (i & 15)) {}
        if (SHARED[5] != i * 5) bad++;
    }
    OUT[2] = bad; OUT[3] = SHARED[6]; OUT[4] = R16(0x04000100) | (u32)R16(0x04000104) << 16; done(3);
    for (;;) {}
}
#elif TEST == 6
/* Code that moves: into fast memory, and two pieces taking turns at one address, as overlays do */
static const u32 pieceA[] = { 0xE0800080, 0xE2800007, 0xE12FFF1E };           /* r0 = r0*3 + 7 */
static const u32 pieceB[] = { 0xE0400FA0, 0xE2200055, 0xE12FFF1E };           /* r0 = (r0 - (r0 >> 31)) ^ 0x55 */
typedef u32 (*fn)(u32);
__attribute__((target("arm"), noinline)) static void sync(void)
{ asm volatile("mov r0, #0\n mcr p15, 0, r0, c7, c10, 4\n mcr p15, 0, r0, c7, c5, 0" ::: "r0", "memory"); }
static void put(u32 at, const u32* c) { for (int i = 0; i < 3; i++) R32(at + i * 4) = c[i]; sync(); }
void program(void)
{
    u32 v = 1;
    for (u32 i = 0; i < 2000; i++)
    {
        put(0x02240000, i & 1 ? pieceB : pieceA); v = ((fn)0x02240000)(v);
        put(0x01FF8000 + (i & 7) * 16, i % 3 ? pieceA : pieceB); v = ((fn)(0x01FF8000 + (i & 7) * 16))(v);
    }
    OUT[2] = v; done(1);
    for (;;) {}
}
#elif TEST == 7
/* Sound: the second processor plays a 440 Hz square wave; nothing to do here */
void program(void) { done(0); for (;;) {} }
#elif TEST == 8 || TEST == 11
/* Saving: the second processor reads the cartridge's save memory, changes it and reads it again (11: the flash chip behind a radio) */
void program(void) { while (SHARED[7] != 0x38) {} OUT[2] = SHARED[8]; OUT[3] = SHARED[9]; done(2); for (;;) {} }
#elif TEST == 9
/* Dividing: both processors ask their system files */
__attribute__((target("arm"), noinline)) static u32 divide(int a, int b)
{ register int q asm("r0") = a; register int r asm("r1") = b; asm volatile("swi 0x090000" : "+r"(q), "+r"(r) :: "r2", "r3", "r12", "lr", "cc", "memory"); return q * 31 + r; }
static u32 divisions(void)
{
    u32 s = 0;
    for (int i = 0; i < 400; i++) s = (s << 5 | s >> 27) ^ divide((i & 1 ? -1 : 1) * (0x1F400000 >> i % 23) + i, (i & 2 ? -1 : 1) * (0xA000 >> i % 13));
    for (int i = 0; i < 32; i++) s = (s << 5 | s >> 27) ^ divide(-0x7FFFFFFF - 1, (int)(1u << i)) ^ divide(-0x7FFFFFFF - 1, -(int)(1u << i % 31));   /* (the last: by itself) */
    return s;
}
void program(void) { OUT[3] = divisions(); while (SHARED[7] != 0x39) {} OUT[2] = SHARED[8]; done(2); for (;;) {} }
#elif TEST == 10
/* Saving without end: the second processor's */
void program(void) { done(0); for (;;) {} }
#endif

#ifndef HOST
__attribute__((naked, section(".start"), target("arm"))) void _start(void)
{ asm volatile("ldr sp, =0x02280000\n mov r0, #0x04000000\n str r0, [r0, #0x208]\n b program"); }
#else
long write_(const char* s, long n) { register long a asm("r0") = 1; register const char* b asm("r1") = s; register long c asm("r2") = n;
  register long d asm("r7") = 4; asm volatile("svc 0" : "+r"(a) : "r"(b), "r"(c), "r"(d) : "memory"); return a; }
__attribute__((target("arm"))) void _start(void)
{
    u32 v[2] = { cpu_sum(20000), both_states(20000) }; char o[18];
    for (int k = 0; k < 2; k++) { for (int i = 0; i < 8; i++) o[k * 9 + i] = "0123456789abcdef"[v[k] >> (28 - 4 * i) & 15]; o[k * 9 + 8] = k ? 10 : 32; }
    write_(o, 18); register long a asm("r0") = 0; register long d asm("r7") = 1; asm volatile("svc 0" :: "r"(a), "r"(d));
}
#endif
