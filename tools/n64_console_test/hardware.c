/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A Nintendo 64 program that uses each part of the console once and writes down what it saw (result[], shown by
 * the test). Written for RecompArch from the public register descriptions on n64brew.dev; no library, no console
 * maker's code. Everything it needs to know from outside: the pad is held as the test holds it. */
typedef unsigned char u8; typedef unsigned short u16; typedef unsigned int u32;
#define REG(a) (*(volatile u32*)(0xA0000000u | (a)))
enum { SP_STATUS = 0x04040010, SP_PC = 0x04080000, MI_INTR = 0x04300008, MI_MASK = 0x0430000C, VI = 0x04400000, AI = 0x04500000,
       PI = 0x04600000, SI = 0x04800000 };
#define UNCACHED(p) ((void*)((u32)(p) | 0x20000000u))
__asm__(".globl _start\n.section .start,\"ax\"\n.set noreorder\n_start: lui $29,0x801f\n jal cmain\n nop\n1: b 1b\n nop\n"
        /* the handler every exception goes to; it only uses k0, k1 and its own memory */
        ".globl handler\nhandler: lui $26,%hi(isr)\n addiu $26,$26,%lo(isr)\n jr $26\n nop\n.globl handler_end\nhandler_end:\n"
        ".set noat\nisr: lui $27,%hi(save)\n addiu $27,$27,%lo(save)\n"
        " sd $1,0($27)\n sd $2,8($27)\n sd $3,16($27)\n sd $4,24($27)\n sd $5,32($27)\n sd $6,40($27)\n sd $7,48($27)\n sd $8,56($27)\n"
        " sd $9,64($27)\n sd $10,72($27)\n sd $11,80($27)\n sd $12,88($27)\n sd $13,96($27)\n sd $14,104($27)\n sd $15,112($27)\n sd $24,120($27)\n"
        " sd $25,128($27)\n sd $31,136($27)\n mfhi $1\n sd $1,144($27)\n mflo $1\n sd $1,152($27)\n"
        " mfc0 $4,$13\n jal interrupt\n addiu $29,$29,-64\n addiu $29,$29,64\n lui $27,%hi(save)\n addiu $27,$27,%lo(save)\n"
        " ld $1,144($27)\n mthi $1\n ld $1,152($27)\n mtlo $1\n"
        " ld $1,0($27)\n ld $2,8($27)\n ld $3,16($27)\n ld $4,24($27)\n ld $5,32($27)\n ld $6,40($27)\n ld $7,48($27)\n ld $8,56($27)\n"
        " ld $9,64($27)\n ld $10,72($27)\n ld $11,80($27)\n ld $12,88($27)\n ld $13,96($27)\n ld $14,104($27)\n ld $15,112($27)\n ld $24,120($27)\n"
        " ld $25,128($27)\n ld $31,136($27)\n eret\n nop\n.previous");
unsigned long long save[24] __attribute__((aligned(16)));
u32 result[20] __attribute__((aligned(16)));
static volatile u32 pictures, ticks, others;
static u16 screen[320 * 240] __attribute__((aligned(64)));
static u8 dma[512] __attribute__((aligned(16))), wave[2][2048] __attribute__((aligned(16)));
static u32 pif[16] __attribute__((aligned(16)));
extern u8 handler[], handler_end[];
/* 16: a program part that lies in memory from the start, and the one that a transfer puts in its place */
__asm__(".balign 32\n.globl part\npart: jr $31\n addiu $2,$0,1\n.balign 32\n.globl other_part\nother_part: jr $31\n addiu $2,$0,2\n.balign 32\n");
extern u32 part(void);
extern u8 other_part[];

static u32 count(void) { u32 c; __asm__ volatile("mfc0 %0,$9\n nop" : "=r"(c)); return c; }
static void compare(u32 c) { __asm__ volatile("mtc0 %0,$11\n nop" : : "r"(c)); }
static void status(u32 s) { __asm__ volatile("mtc0 %0,$12\n nop\n nop\n nop" : : "r"(s)); }
static void write_back(void* p, u32 n) { for (u32 a = (u32)p & ~15u; a < (u32)p + n; a += 16) __asm__ volatile(".set push\n.set mips3\ncache 0x19,0(%0)\n.set pop" : : "r"(a)); }
static void forget(void* p, u32 n) { for (u32 a = (u32)p & ~15u; a < (u32)p + n; a += 16) __asm__ volatile(".set push\n.set mips3\ncache 0x15,0(%0)\n.set pop" : : "r"(a)); }

void interrupt(u32 cause)
{
    if (cause & 0x8000) { ticks++; compare(count() + 46875 * 5); }       /* five milliseconds on */
    if (cause & 0x0400)
    {
        u32 who = REG(MI_INTR);
        if (who & 8) { pictures++; REG(VI + 0x10) = 0; }
        if (who & 4) REG(AI + 0x0C) = 0;
        if (who & 2) REG(SI + 0x18) = 0;
        if (who & 16) REG(PI + 0x10) = 2;
    }
    if (cause & 0x7C) others++;
}
static void pi_wait(void) { while (REG(PI + 0x10) & 3) ; }
static void si_wait(void) { while (REG(SI + 0x18) & 3) ; }

void cmain(void)
{
    /* 9 to 12: how the console starts a program, and all of its memory */
    __asm__ volatile("mfc0 %0,$12" : "=r"(result[9]));
    result[10] = *(u32*)0x80000318;
    for (u32 at = 0x1FFFF0; at < result[10]; at += 0x200000) { REG(at) = at; }
    for (u32 at = 0x1FFFF0; at < result[10]; at += 0x200000) result[11] += REG(at) == at;
    result[12] = REG(PI + 0x14) << 16 | REG(PI + 0x18) << 8 | REG(PI + 0x1C) << 4 | REG(PI + 0x20);

    for (u32 i = 0; i < (u32)(handler_end - handler); i += 4) *(volatile u32*)(0xA0000180u + i) = *(u32*)(handler + i);

    /* 0, 1: the cartridge by DMA and word by word */
    write_back(dma, 512);
    REG(PI) = (u32)dma & 0x1FFFFFFF; REG(PI + 4) = 0x10000000; REG(PI + 12) = 511;
    pi_wait(); forget(dma, 512);
    for (u32 i = 0; i < 512; i += 4) result[0] += *(u32*)(dma + i) == REG(0x10000000 + i);
    result[1] = *(u32*)(dma + 0x3C);

    /* 16: code that a transfer replaces. The instruction cache has the old part no longer: a part 1 MB further on, which it keeps in the
     * same place, has run since. So nothing tells the processor of the new one */
    result[16] = part() << 8;
    u32* const same_place = (u32*)((u32)part + 0x100000);
    same_place[0] = 0x03E00008; same_place[1] = 0;     /* jr ra; nop */
    write_back(same_place, 32);
    ((void (*)(void))same_place)();
    REG(PI) = (u32)part & 0x1FFFFFFF; REG(PI + 4) = 0x10001000 + (u32)other_part - 0x80001000u; REG(PI + 12) = 31;
    pi_wait();
    result[16] |= part();

    /* 2: the cartridge's save memory: write, read back */
    for (u32 i = 0; i < 512; i++) dma[i] = (u8)(i * 7 + 3);
    write_back(dma, 512);
    REG(PI + 0x24) = 5; REG(PI + 0x28) = 12; REG(PI + 0x2C) = 13; REG(PI + 0x30) = 2;
    REG(PI) = (u32)dma & 0x1FFFFFFF; REG(PI + 4) = 0x08000000; REG(PI + 8) = 511;
    pi_wait();
    for (u32 i = 0; i < 512; i++) dma[i] = 0;
    write_back(dma, 512);
    REG(PI + 12) = 511;       /* (both addresses moved on: set them again) */
    pi_wait();
    REG(PI) = (u32)dma & 0x1FFFFFFF; REG(PI + 4) = 0x08000000; REG(PI + 12) = 511;
    pi_wait(); forget(dma, 512);
    for (u32 i = 0; i < 512; i++) result[2] += dma[i] == (u8)(i * 7 + 3);

    /* 3: the signal processor: adds two numbers in its memory and stops */
    REG(0x04001000) = 0x8C010000;  /* lw at, 0(zero) */
    REG(0x04001004) = 0x8C020004;  /* lw v0, 4(zero) */
    REG(0x04001008) = 0x00221820;  /* add v1, at, v0 */
    REG(0x0400100C) = 0xAC030008;  /* sw v1, 8(zero) */
    REG(0x04001010) = 0x0000000D;  /* break */
    REG(0x04000000) = 0x12345678; REG(0x04000004) = 0x11111111;
    REG(SP_PC) = 0; REG(SP_STATUS) = 1 | 4;
    while (!(REG(SP_STATUS) & 1)) ;
    result[3] = REG(0x04000008);

    /* 13: single bytes and half words of it (0x12345678 at 0) */
    result[13] = *(volatile u8*)0xA4000003 << 24 | *(volatile u8*)0xA4000001 << 16 | *(volatile u16*)0xA4000002;
    result[13] ^= *(volatile u8*)0xA4000000;            /* (a whole number bigger than a byte would show in the upper bits) */

    /* 14: one write that the console repeats over 64 bytes, and one after it that it doesn't */
    for (int i = 0; i < 24; i++) ((volatile u32*)UNCACHED(dma))[i] = 0;
    REG(0x04300000) = 0x100 | 63;
    *(volatile u32*)UNCACHED(dma) = 0x12345678;
    *(volatile u32*)UNCACHED(dma + 72) = 1;
    for (int i = 0; i < 24; i++) result[14] += ((volatile u32*)UNCACHED(dma))[i] == 0x12345678;
    result[14] = result[14] << 8 | ((volatile u32*)UNCACHED(dma))[18];

    /* 4, 5: the first pad */
    for (int i = 0; i < 16; i++) ((volatile u32*)UNCACHED(pif))[i] = 0;
    ((volatile u32*)UNCACHED(pif))[0] = 0xFF010401; ((volatile u32*)UNCACHED(pif))[1] = 0xFFFFFFFF;
    ((volatile u32*)UNCACHED(pif))[2] = 0xFE000000; ((volatile u32*)UNCACHED(pif))[15] = 1;
    REG(SI) = (u32)pif & 0x1FFFFFFF; REG(SI + 0x10) = 0x1FC007C0; si_wait();
    REG(SI) = (u32)pif & 0x1FFFFFFF; REG(SI + 4) = 0x1FC007C0; si_wait();
    result[4] = ((volatile u32*)UNCACHED(pif))[0];
    result[5] = ((volatile u32*)UNCACHED(pif))[1];

    /* the picture: coloured bars, 320x240, 16 bits */
    for (int y = 0; y < 240; y++) for (int x = 0; x < 320; x++)
        screen[y * 320 + x] = (u16)((x / 40 & 1 ? 0xF800 : 0) | (x / 40 & 2 ? 0x07C0 : 0) | (x / 40 & 4 ? 0x003E : 0) | 1);
    write_back(screen, sizeof screen);
    static const u32 vi[14] = { 0x3202, 0, 320, 2, 0, 0x03E52239, 0x20D, 0xC15, 0x0C150C15, 0x006C02EC, 0x002501FF, 0x000E0204, 0x200, 0x400 };
    for (int i = 0; i < 14; i++) REG(VI + 4 * i) = i == 1 ? (u32)screen & 0x1FFFFFFF : vi[i];

    /* sound: a 500 Hz square wave, 32 kHz, two buffers */
    for (int b = 0; b < 2; b++) { for (int i = 0; i < 512; i++) ((u32*)wave[b])[i] = i / 32 & 1 ? 0x20002000 : 0xE000E000; write_back(wave[b], 2048); }
    REG(AI + 0x10) = 48681818 / 32000 - 1; REG(AI + 0x14) = 15; REG(AI + 8) = 1;
    for (int b = 0; b < 2; b++) { REG(AI) = (u32)wave[b] & 0x1FFFFFFF; REG(AI + 4) = 2048; }

    /* 6, 7: interrupts: pictures and timer ticks in half a second */
    REG(MI_MASK) = 0x080 | 0x020 | 0x008;             /* picture, sound and pads on */
    compare(count() + 46875 * 5);
    u32 from = count();
    status(0x24008401);
    while (count() - from < 46875000 / 2) ;
    result[6] = pictures; result[7] = ticks;
    /* 14 too: a program that sees the picture chip at the line of its interrupt has had the interrupt */
    for (int i = 0; i < 10; i++)
    {
        while (REG(VI + 0x10) >> 1 == 1) ;
        const u32 before = pictures;
        while (REG(VI + 0x10) >> 1 != 1) ;
        result[14] += (pictures == before + 1) << 16;
    }
    status(0x24000000);
    result[8] = others;
    result[15] = 0x600D600D;
    /* what a program prints: a lot of it, and a last word */
    for (u32 i = 0; i < 0x2000; i += 4) { REG(0x13FF0020 + i) = 0x2E2E2E2E; pi_wait(); }
    for (int i = 0; i < 20; i++) { REG(0x13FF0014) = 0x2000; pi_wait(); }
    REG(0x13FF0020) = 0x656E640A; pi_wait(); REG(0x13FF0014) = 4; pi_wait();
    write_back(result, sizeof result);
    /* with A, B, Z and Start held, nothing else, no picture comes any more: its first line is past the last one */
    if (result[5] == 0xF0000000) REG(VI + 0x28) = 0x03FF03FF;
    for (;;) ;
}
