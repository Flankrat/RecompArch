/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What the PlayStation test programs share: the hardware's registers (public documents), and where results go.
 * No SDK, no system calls: each program sets the console up itself. */
#ifndef CONSOLE_H
#define CONSOLE_H
typedef unsigned int u32; typedef unsigned short u16; typedef unsigned char u8; typedef int s32; typedef short s16;
#define R32(a) (*(volatile u32*)(a))
#define R16(a) (*(volatile u16*)(a))
#define R8(a) (*(volatile u8*)(a))
#define GP0 R32(0x1F801810)
#define GP1 R32(0x1F801814)
#define I_STAT R32(0x1F801070)
#define I_MASK R32(0x1F801074)
#define RESULTS ((volatile u32*)0x801F0000) /* how many, then the numbers */
static void put(u32 v) { const u32 n = RESULTS[0] + 1; RESULTS[n] = v; RESULTS[0] = n; }
/* the test measures the sound while this is 1, 2 or 3 and keeps the three apart */
#define LISTEN (*(volatile u32*)0x801EFF00)
static void end(void) { __asm__ volatile("break"); for (;;) {} }

static void gpu_ready(void) { while (!(GP1 & 1u << 26)) {} }
/* 320 x 240, 15 bits, drawing at the top left corner, picture on */
static void gpu_start(void)
{
    GP1 = 0x00000000;
    GP1 = 0x08000001;             /* 320 x 240, NTSC */
    GP1 = 0x06000000u | 0x260 | (0x260 + 320 * 8) << 12;
    GP1 = 0x07000000u | 0x10 | (0x10 + 240) << 10;
    GP1 = 0x05000000;
    GP0 = 0xE1000400;             /* drawing to the shown picture allowed, no dither */
    GP0 = 0xE2000000;
    GP0 = 0xE3000000;
    GP0 = 0xE4000000u | 319 | 239 << 10;
    GP0 = 0xE5000000;
    GP0 = 0xE6000000;
    GP1 = 0x03000000;
}
static void fill(u32 color, u32 x, u32 y, u32 w, u32 h)
{
    gpu_ready();
    GP0 = 0x02000000u | color; GP0 = y << 16 | x; GP0 = h << 16 | w;
}
/* one word (two pixels) back out of video memory */
static u32 pixels(u32 x, u32 y)
{
    gpu_ready();
    GP0 = 0x01000000;
    GP0 = 0xC0000000; GP0 = y << 16 | x; GP0 = 1u << 16 | 2;
    while (!(GP1 & 1u << 27)) {}
    return GP0;
}

#ifdef CACHE_EMPTY
/* Empties the instruction cache as the processor lets a program do it: from uncached code, with the cache cut off from
 * memory and its test bit on, a store into every line makes the line's four words invalid. */
extern u32 cache_out[];
__asm__(".text\n.set push\n.set noreorder\n.globl cache_out\ncache_out:\n"
        "mfc0 $8, $12\nnop\nmtc0 $0, $12\nnop\nlui $9, 0xFFFE\nli $10, 0x804\nsw $10, 0x130($9)\n"
        "lui $11, 1\nmtc0 $11, $12\nnop\nnop\nmove $12, $0\nli $13, 0x1000\n"
        "1: sw $0, 0($12)\naddiu $12, $12, 16\nbne $12, $13, 1b\nnop\n"
        "mtc0 $0, $12\nnop\nnop\nlui $10, 1\nori $10, $10, 0xE988\nsw $10, 0x130($9)\nmtc0 $8, $12\nnop\nnop\njr $31\nnop\n.set pop\n");
static void cache_empty(void) { ((void (*)(void))((u32)cache_out | 0x20000000))(); }
#endif

/* Exceptions: `handler` is copied to 80000080. It keeps every register but k0 and k1, calls on_interrupt()
 * on a stack of its own and goes on where the program was. */
void on_interrupt(void);
extern u32 handler[], handler_end[];
__asm__(".text\n.set push\n.set noreorder\n.set noat\n"
        ".globl handler\nhandler:\n"
        "lui $26, %hi(enter)\naddiu $26, $26, %lo(enter)\njr $26\nnop\n.globl handler_end\nhandler_end:\n"
        "enter:\nlui $26, 0x801E\n"
        "sw $1, 4($26)\nsw $2, 8($26)\nsw $3, 12($26)\nsw $4, 16($26)\nsw $5, 20($26)\nsw $6, 24($26)\nsw $7, 28($26)\n"
        "sw $8, 32($26)\nsw $9, 36($26)\nsw $10, 40($26)\nsw $11, 44($26)\nsw $12, 48($26)\nsw $13, 52($26)\nsw $14, 56($26)\nsw $15, 60($26)\n"
        "sw $24, 64($26)\nsw $25, 68($26)\nsw $29, 72($26)\nsw $31, 76($26)\nmfhi $27\nsw $27, 80($26)\nmflo $27\nsw $27, 84($26)\n"
        "mfc0 $27, $14\nnop\nsw $27, 88($26)\n"
        "addiu $29, $26, -32\njal on_interrupt\nnop\n"
        "lui $26, 0x801E\nlw $27, 80($26)\nnop\nmthi $27\nlw $27, 84($26)\nnop\nmtlo $27\n"
        "lw $1, 4($26)\nlw $2, 8($26)\nlw $3, 12($26)\nlw $4, 16($26)\nlw $5, 20($26)\nlw $6, 24($26)\nlw $7, 28($26)\n"
        "lw $8, 32($26)\nlw $9, 36($26)\nlw $10, 40($26)\nlw $11, 44($26)\nlw $12, 48($26)\nlw $13, 52($26)\nlw $14, 56($26)\nlw $15, 60($26)\n"
        "lw $24, 64($26)\nlw $25, 68($26)\nlw $29, 72($26)\nlw $31, 76($26)\nlw $27, 88($26)\nnop\njr $27\n.word 0x42000010\n"
        ".set pop\n");
static void interrupts_on(u32 mask)
{
    u32 n, status;
    for (n = 0; handler + n < handler_end; n++) R32(0x80000080u + 4 * n) = handler[n];
    I_STAT = 0;
    I_MASK = mask;
    __asm__ volatile("mfc0 %0, $12\n nop" : "=r"(status));
    __asm__ volatile("mtc0 %0, $12\n nop\n nop" : : "r"(status | 0x401u));
}
#endif
