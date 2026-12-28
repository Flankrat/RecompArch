/* SPDX-License-Identifier: GPL-3.0-or-later
   The Nintendo DS test programs, second processor. The same program for every test: buttons and touch into shared
   memory, answers to test 5, the tone of test 7, the save memory of tests 8, 10 and 11, the divisions of test 9. */
typedef unsigned int u32; typedef unsigned short u16; typedef unsigned char u8;
#define R32(a) (*(volatile u32*)(a))
#define R16(a) (*(volatile u16*)(a))
#define SHARED ((volatile u32*)0x02201000)
static u32 spi(u32 cnt, u32 v) { while (R16(0x040001C0) & 0x80) {} R16(0x040001C0) = cnt; R16(0x040001C2) = v; while (R16(0x040001C0) & 0x80) {} return R16(0x040001C2) & 0xFF; }
static u32 tsc(u32 cmd) { spi(0x8A01, cmd); u32 h = spi(0x8A01, 0); u32 l = spi(0x8201, 0); return (h << 8 | l) >> 3 & 0xFFF; }
#if TEST == 8 || TEST == 10
/* the cartridge's save memory: an EEPROM with 16-bit addresses on the cartridge's serial bus */
static u32 aux(u32 v, int more) { R16(0x040001A0) = 0xA000 | (more ? 0x40 : 0); R16(0x040001A2) = v; while (R16(0x040001A0) & 0x80) {} return R16(0x040001A2) & 0xFF; }
static u32 save_read(void) { aux(3, 1); aux(0, 1); aux(0x40, 1); u32 v = 0; for (int i = 0; i < 4; i++) v |= aux(0, i < 3) << (i * 8); return v; }
static void save_write(u32 v)
{
    aux(6, 0); aux(2, 1); aux(0, 1); aux(0x40, 1); for (int i = 0; i < 4; i++) aux(v >> (i * 8) & 0xFF, i < 3);
    for (;;) { aux(5, 1); if (!(aux(0, 0) & 1)) break; }
}
#endif
#if TEST == 11
/* a cartridge whose save is a flash chip behind its Bluetooth controller: orders to the controller, and its answers */
static u32 aux(u32 v, int more) { R16(0x040001A0) = 0xA000 | (more ? 0x40 : 0); R16(0x040001A2) = v; while (R16(0x040001A0) & 0x80) {} return R16(0x040001A2) & 0xFF; }
static u32 order(u32 code, u32 at, u32 v, int n)                              /* n bytes of v after the address; the word in the answer */
{
    aux(1, 1); aux(0, 1); aux(0, 1); aux(8 + n, 1); aux(1, 1); aux(code & 0xFF, 1); aux(code >> 8, 1); aux(4 + n, 1);
    for (int i = 0; i < 4; i++) aux(at >> (i * 8) & 0xFF, i < 3 || n);
    for (int i = 0; i < n; i++) aux(v >> (i * 8) & 0xFF, i < n - 1);
    for (;;)
    {
        u32 there = aux(2, 1), w = 0;
        for (int i = 1; i < 15; i++) { u32 b = aux(2, i < 14); if (i > 10) w |= b << ((i - 11) * 8); }
        if (there == 1) return w;
    }
}
static u32 flash_read(void) { return order(0xFCED, 0x11000, 4, 1); }
#endif
#if TEST == 9
static u32 divide(int a, int b)                                               /* the system file's division: quotient and rest */
{ register int q asm("r0") = a; register int r asm("r1") = b; asm volatile("swi 0x090000" : "+r"(q), "+r"(r) :: "r2", "r3", "r12", "lr", "cc", "memory"); return q * 31 + r; }
static u32 divisions(void)
{
    u32 s = 0;
    for (int i = 0; i < 400; i++) s = (s << 5 | s >> 27) ^ divide((i & 1 ? -1 : 1) * (0x1F400000 >> i % 23) + i, (i & 2 ? -1 : 1) * (0xA000 >> i % 13));
    for (int i = 0; i < 32; i++) s = (s << 5 | s >> 27) ^ divide(-0x7FFFFFFF - 1, (int)(1u << i)) ^ divide(-0x7FFFFFFF - 1, -(int)(1u << i % 31));   /* (the last: by itself) */
    return s;
}
#endif
void program(void)
{
#if TEST == 7
    static u8 wave[64] __attribute__((aligned(4)));
    for (int i = 0; i < 64; i++) wave[i] = i < 32 ? 0x60 : 0xA0;
    R16(0x04000304) = 1; R16(0x04000504) = 0x200; R16(0x04000500) = 0x807F;
    R32(0x04000404) = (u32)wave; R16(0x04000408) = (u16)-(16756991 / (440 * 64)); R16(0x0400040A) = 0; R32(0x0400040C) = 16;
    R32(0x04000400) = 0x8840007F;                                             /* 8 bits, repeat, middle, full volume */
#endif
#if TEST == 8
    u32 v = save_read(); SHARED[8] = v;
    save_write(v == 0xFFFFFFFF ? 0x1234 : v + 1); SHARED[9] = save_read(); SHARED[7] = 0x38;
#endif
#if TEST == 11
    /* one change a start: a new chip gets two words; an even word is written over with the next one; an odd one's sector is erased */
    u32 v = flash_read(); SHARED[8] = v;
    if (v == 0xFFFFFFFF) { order(0xFCEC, 0x11000, 0x1234, 4); order(0xFCEC, 0x30000, 0x5AFE, 4); }
    else if (v & 1) order(0xFCEE, 0x11000, 0, 0);
    else order(0xFCEC, 0x11000, v + 1, 4);
    SHARED[9] = flash_read(); SHARED[7] = 0x38;
#endif
#if TEST == 9
    SHARED[8] = divisions(); SHARED[7] = 0x39;
#endif
#if TEST == 10
    /* never leaves its save memory alone: a counter, and as many writes as fit */
    for (u32 v = save_read() + 1;; v++) save_write(v);
#endif
    u32 last = 0, bad = 0, n = 0;
    SHARED[4] = 0; SHARED[6] = 0; SHARED[0] = 0x37;
    for (;;)
    {
#if TEST == 5
        u32 i = R16(0x04000180) & 15;
        if (i != last) { last = i; n++; if (SHARED[4] != n * 3) SHARED[6] = ++bad; SHARED[5] = n * 5; R16(0x04000180) = i << 8; }
#else
        (void)last; (void)bad; (void)n;
        while (R16(0x04000004) & 1) {} while (!(R16(0x04000004) & 1)) {}
        u32 ext = R16(0x04000136);
        if (!(ext & 0x40)) { u32 y = tsc(0x91), x = tsc(0xD1); SHARED[2] = x | y << 16; } else SHARED[2] = 0;
        SHARED[1] = ext & 0x7F;
#endif
    }
}
__attribute__((naked, section(".start"))) void _start(void)
{ asm volatile("ldr sp, =0x0380FF00\n mov r0, #0x04000000\n str r0, [r0, #0x208]\n b program"); }
