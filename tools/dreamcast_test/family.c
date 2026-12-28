// SPDX-License-Identifier: GPL-3.0-or-later
// family.c: a small Dreamcast program of our own for the test of the console family (tools/tests/test_dreamcast_family.py):
// it says what the first controller holds, shows it as a colour, saves, and ends. Needs nothing from a console or an SDK.
//   any change of the controller    a line "pad BUTTONS STICKS", and the screen in another colour
//   A    adds 1 to a number kept in the memory unit's block 100, and says it ("saved N"); from then on a tone of 441 Hz plays
//        (with Right, Left or Down held: the memory unit of the second, third or fourth port)
//   X    calls a function whose address only a run can tell ("hidden N"), and multiplies and adds in one step ("fmac N")
//   Y    says something for ever; with Down held, its watchdog starts the console again and again
//                         B    runs an instruction that doesn't exist (a crash)
//   Start    says "bye" and ends
//
// Building it again (Linux; the finished files are in the repository so tests need no SH-4 compiler):
//   sh-elf-gcc -O2 -ml -ffreestanding -fno-pic -fno-builtin -nostdlib -static
//       -fno-tree-loop-distribute-patterns -Wl,--build-id=none -T demo.ld family.c -o family.elf
//   sh-elf-strip family.elf && sh-elf-objcopy -O binary family.elf family.bin
// Made with GCC 15.2.0 and binutils 2.44 as KallistiOS' own scripts build them.
typedef unsigned int u32;
typedef unsigned short u16;
typedef unsigned char u8;
#define R32(a) (*(volatile u32*)(a))
#define R16(a) (*(volatile u16*)(a))
#define R8(a) (*(volatile u8*)(a))
#define SB(a) R32(0xA05F6000 + (a))
#define PVR(a) R32(0xA05F8000 + (a))
#define UNCACHED(p) (((u32)(p) & 0x1FFFFFFF) | 0xA0000000)
#define PHYSICAL(p) ((u32)(p) & 0x1FFFFFFF)

// The console has set the stack and emptied the memory; returning from here ends the program
__asm__(".section .start,\"ax\"\n .global _start\n_start:\n"
        " sts.l pr,@-r15\n mov.l 1f,r0\n jsr @r0\n nop\n lds.l @r15+,pr\n rts\n nop\n .align 2\n1: .long _main\n.text\n");

static void put(char c) { while (!(R16(0xFFE80010) & 0x20)) { } R8(0xFFE8000C) = c; }
static void say(const char* s) { while (*s) put(*s++); }
static void hex(u32 v) { for (int i = 28; i >= 0; i -= 4) put("0123456789ABCDEF"[v >> i & 15]); }

static u32 request[64] __attribute__((aligned(32))), answer[256] __attribute__((aligned(32)));
static volatile u32* maple(int command, int address, int words, const u32* data)
{
    volatile u32 *q = (volatile u32*)UNCACHED(request), *a = (volatile u32*)UNCACHED(answer);
    q[0] = 0x80000000u | words;
    q[1] = PHYSICAL(answer);
    q[2] = command | address << 8 | words << 24;
    for (int i = 0; i < words; i++) q[3 + i] = data[i];
    a[0] = 0;
    SB(0xC04) = PHYSICAL(request);
    SB(0xC18) = 1;
    while (SB(0xC18) & 1) { }
    return a;
}

static void save(int port)
{
    u32 q[2 + 32];
    u32 n = 1;
    q[0] = 0x02000000, q[1] = 100u << 24;                   // (a block's number: upper byte first)
    volatile u32* a = maple(11, port << 6 | 0x01, 2, q);
    if ((a[0] & 0xFF) == 8) n = a[3] + 1;
    else return say("no memory unit\n");
    for (int part = 0; part < 4; part++)
    {
        q[1] = 100u << 24 | part << 8;
        for (int i = 0; i < 32; i++) q[2 + i] = n + i + part * 32;
        maple(12, port << 6 | 0x01, 34, q);
    }
    say("saved "), hex(n), put('\n');
}

// Voice 0 of the sound chip, by itself: 8 bits, 50 samples up at half the loudest and 50 down, round and round
static void tone(void)
{
    volatile u32 *wave = (volatile u32*)0xA0810000, *chip = (volatile u32*)0xA0700000;
    for (int i = 0; i < 25; i++) wave[i] = i < 12 ? 0x40404040 : i == 12 ? 0xC0C04040 : 0xC0C0C0C0;
    chip[0x2800 / 4] = 15;
    chip[1] = 0, chip[2] = 0, chip[3] = 100, chip[4] = 0x1F, chip[5] = 0x1F, chip[6] = 0, chip[7] = 0, chip[9] = 0xF00, chip[10] = 0;
    chip[0] = 0xC000 | 0x200 | 0x80 | 1;
}

static __attribute__((noinline)) u32 hidden(u32 n) { u32 v = 1; while (n--) v = v * 3 + 1; return v; }
static volatile u32 where = 0;
// (1 + 2^-12)^2 - (1 + 2^-11): 2^-24 (33800000) when only the end is rounded, 0 when the product is rounded first
static u32 fmac(void)
{
    u32 a = 0x3F800800, c = 0xBF801000, r;
    __asm__("lds %1,fpul\n fsts fpul,fr0\n fsts fpul,fr1\n lds %2,fpul\n fsts fpul,fr2\n fmac fr0,fr1,fr2\n flds fr2,fpul\n sts fpul,%0"
            : "=r"(r) : "r"(a), "r"(c) : "fr0", "fr1", "fr2", "fpul");
    return r;
}

static void wait_for_picture(void)
{
    while (PVR(0x10C) & 0x2000) { }                         // the part of the screen's beat in which nothing is drawn
    while (!(PVR(0x10C) & 0x2000)) { }
}

int main(void)
{
    R16(0xFFE80008) = 0x30;                                 // serial port: send and receive
    say("RecompArch Dreamcast family test\n");
    PVR(0x08) = 7, PVR(0x08) = 0;
    PVR(0xD0) = 0x100, PVR(0xD8) = 524 << 16 | 857, PVR(0xCC) = 0x15 << 16 | 0x208, PVR(0xD4) = 0x007E0345, PVR(0xDC) = 0x00280208;
    PVR(0xEC) = 0xA8, PVR(0xF0) = 0x280028, PVR(0xE8) = 0x00160000;
    PVR(0x50) = 0;
    PVR(0x5C) = 1 << 20 | 239 << 10 | 159;                  // 320x240, 565
    PVR(0x44) = 0x00800005;
    SB(0xC80) = 0xC3500000, SB(0xC8C) = 0x6155404F, SB(0xC10) = 0, SB(0xC14) = 1;
    where = (u32)hidden + 0x10000001;                       // (no word of the file is the address itself)
    u32 held = ~0u, sticks = 0, presses = 0;
    for (;;)
    {
        wait_for_picture();
        const u32 condition[1] = {0x01000000};
        volatile u32* a = maple(9, 0x20, 1, condition);
        const u32 there = (a[0] & 0xFF) == 8, now = there ? ~a[2] & 0xFFFF : 0, more = there ? a[2] & 0xFFFF0000 : 0, s = there ? a[3] : 0;
        if (now == held && s == sticks) continue;
        const u32 pressed = now & ~(held == ~0u ? 0 : held);
        held = now, sticks = s;
        say(there ? "pad " : "no pad "), hex(now | more), put(' '), hex(s), put('\n');
        const u32 colour = (now * 0x1234567u >> 8 & 0xFFFF) | 0x0841;
        volatile u32* screen = (volatile u32*)0xA5000000;
        for (int i = 0; i < 320 * 240 / 2; i++) screen[i] = colour | colour << 16;
        if (pressed & 0x04) save(now & 0x80 ? 1 : now & 0x40 ? 2 : now & 0x20 ? 3 : 0), tone();
        if (pressed & 0x400) say("hidden "), hex(((u32(*)(u32))(where - 0x10000001))(++presses * 100)), put('\n'), say("fmac "), hex(fmac()), put('\n');
        if ((pressed & 0x200) && (now & 0x20)) for (R16(0xFFC00008) = 0x5A00, R16(0xFFC0000C) = 0xA5C0;;) { }
        while (pressed & 0x200) say("on and on\n");
        if (pressed & 0x02) __asm__ volatile(".word 0xFFFD");
        if (pressed & 0x08) return say("bye\n"), 0;
    }
}
