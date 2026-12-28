// SPDX-License-Identifier: GPL-3.0-or-later
// saver.c: a small Dreamcast program of our own for the tests of stopping (tools/tests/test_dreamcast_family.py): it saves all the
// time, or hangs. What the controller holds when it starts decides:
//   A    a save takes a third of a second, as a real one does, then a second without one
//   B    a save in every picture, without an end
//   X    a loop with every interrupt off             Y    a loop of exceptions, each from the handler of the one before
//   Up   a loop that changes its own code            Down a system call in a loop, for ever
// A save: the 512 bytes of the memory unit's block 100, in four parts, are N, N + 1, N + 2 ...; after it comes the line "saved N".
// Needs nothing from a console or an SDK. Building it again: as family.c, which says how (saver.c and saver.elf; no .bin).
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

static void pictures(int n)
{
    while (n--)
    {
        while (PVR(0x10C) & 0x2000) { }
        while (!(PVR(0x10C) & 0x2000)) { }
    }
}

static void saver(int slow)
{
    u32 q[2 + 32];
    q[0] = 0x02000000, q[1] = 100u << 24;
    volatile u32* a = maple(11, 1, 2, q);
    u32 n = (a[0] & 0xFF) == 8 ? a[3] : 0;
    say("found "), hex(n), put('\n');
    for (;;)
    {
        n++;
        for (int part = 0; part < 4; part++)
        {
            q[1] = 100u << 24 | part << 8;
            for (int i = 0; i < 32; i++) q[2 + i] = n + i + part * 32;
            maple(12, 1, 34, q);
            if (slow && part < 3) pictures(7);
        }
        say("saved "), hex(n), put('\n');
        pictures(slow ? 60 : 1);
    }
}

// (an exception while exceptions are blocked starts the console again; so the handler lets them happen before it makes one)
__asm__(".text\n .align 10\n_again:\n .org _again + 0x100\n stc sr,r0\n mov.l 1f,r1\n and r1,r0\n ldc r0,sr\n trapa #1\n nop\n .align 2\n1: .long 0xEFFFFFFF\n .org _again + 0x700\n");
extern void again(void);

static void changing(void)
{
    static u16 code[16] __attribute__((aligned(32)));
    for (u32 n = 0;; n++)
    {
        code[0] = 0xE000 | (n & 0x7F), code[1] = 0x000B, code[2] = 0x0009;          // mov #n,r0; rts; nop
        __asm__ volatile("ocbwb @%0" : : "r"(code));
        R32(0xFF00001C) = R32(0xFF00001C) | 0x800;                                  // the instruction cache is empty now
        __asm__ volatile("nop\n nop\n nop\n nop\n nop\n nop\n nop\n nop\n");
        if (((u32(*)(void))code)() != (n & 0x7F)) say("BAD: old code\n");
    }
}

int main(void)
{
    R16(0xFFE80008) = 0x30;                                 // serial port: send and receive
    PVR(0x08) = 7, PVR(0x08) = 0;
    PVR(0xD0) = 0x100, PVR(0xD8) = 524 << 16 | 857, PVR(0xCC) = 0x15 << 16 | 0x208, PVR(0xD4) = 0x007E0345, PVR(0xDC) = 0x00280208;
    PVR(0xEC) = 0xA8, PVR(0xF0) = 0x280028, PVR(0xE8) = 0x00160000;
    PVR(0x50) = 0;
    PVR(0x5C) = 1 << 20 | 239 << 10 | 159;                  // 320x240, 565
    PVR(0x44) = 0x00800005;
    SB(0xC80) = 0xC3500000, SB(0xC8C) = 0x6155404F, SB(0xC10) = 0, SB(0xC14) = 1;
    pictures(1);
    const u32 condition[1] = {0x01000000};
    const u32 held = ~maple(9, 0x20, 1, condition)[2] & 0xFFFF;
    say("held "), hex(held), put('\n');
    if (held & 0x04) saver(1);
    if (held & 0x02) saver(0);
    if (held & 0x400) { __asm__ volatile("ldc %0,sr" : : "r"(0x600000F0)); for (;;) { } }
    if (held & 0x200)
    {
        __asm__ volatile("ldc %0,vbr\n trapa #1\n nop" : : "r"(again));
    }
    if (held & 0x10) changing();
    if (held & 0x20)
    {
        // the console's disc call 4 (what is in the drive), for ever
        static u32 state[2];
        for (;;) ((int (*)(u32, u32, u32, u32))R32(0x8C0000BC))((u32)state, 0, 0, 4);
    }
    return say("nothing\n"), 0;
}
