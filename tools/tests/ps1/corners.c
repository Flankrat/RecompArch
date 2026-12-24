/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Where compiled code and the core meet: code that changes in every way a program can change it, a load that lands in the next
 * function, stores into a cache cut off from memory, interrupts that come nearer, clocks over the end of a frame. */
#define CACHE_EMPTY
#include "console.h"
__asm__(".section .start,\"ax\",@progbits\n.globl _start\n_start:\nj main\nnop\n.text\n");
static volatile u32 ticks, blanks;
void on_interrupt(void)
{
    const u32 due = I_STAT & I_MASK;
    if (due & 1) blanks++;
    if (due & 0x20) ticks++;
    I_STAT = ~due;
}
/* Each: li $2, n; jr $31; addu $2, $2, $4. They fill whole cache lines, so one that changes leaves its neighbours alone. */
#define PIECE(name, n) __asm__(".text\n.p2align 4\n.set push\n.set noreorder\n.globl " #name "\n" #name ":\nli $2, " #n "\njr $31\naddu $2, $2, $4\nnop\n.set pop\n"); extern u32 name[];
PIECE(p0, 100) PIECE(p1, 200) PIECE(p2, 300) PIECE(p3, 400) PIECE(p4, 500)
typedef u32 (*Fn)(u32);
#define RUN(p, x) ((Fn)(p))(x)
#define LI(n) (0x24020000 | (n))

/* $2 is loaded in the call's delay slot: the function's first instruction still sees the old value */
extern u32 late_load(const u32* p);
__asm__(".text\n.set push\n.set noreorder\n.globl late_load\nlate_load:\nmove $9, $31\nla $10, late_there\nli $2, 5\njalr $10\nlw $2, 0($4)\n"
        "sll $3, $3, 16\nor $2, $3, $8\njr $9\nnop\n.p2align 4\n.globl late_there\nlate_there:\nmove $3, $2\nmove $8, $2\njr $31\nnop\n.set pop\n");
/* $2 is loaded in the slot of a return, then in the slot of a call, and the first instruction there doesn't name it: compiled code
 * may let the value land at once, but it must land. p[0] comes back in the lower half, p[1] in the upper; 5 or 6: a value was lost */
extern u32 late_values(const u32* p);
__asm__(".text\n.set push\n.set noreorder\n.globl late_values\nlate_values:\nmove $9, $31\nla $10, late_out\nla $11, late_in\njalr $10\nnop\n"
        "li $8, 0\nmove $12, $2\nli $2, 6\njalr $11\nlw $2, 4($4)\n"
        "sll $3, $3, 16\nor $2, $3, $12\njr $9\nnop\n.p2align 4\n.globl late_out\nlate_out:\nli $2, 5\njr $31\nlw $2, 0($4)\nnop\n"
        ".globl late_in\nlate_in:\nli $8, 0\nmove $3, $2\njr $31\nnop\n.set pop\n");
/* a store while the cache is cut off (Status bit 16) must not reach memory; the function runs from cached memory */
extern void lost_store(u32* p, u32 v);
__asm__(".text\n.set push\n.set noreorder\n.globl lost_store\nlost_store:\nmfc0 $8, $12\nlui $9, 1\nmtc0 $9, $12\nnop\nnop\nb 1f\nnop\n1: sw $5, 0($4)\nnop\nmtc0 $8, $12\nnop\nnop\njr $31\nnop\n.set pop\n");

static u32 clock8(void) { return R16(0x1F801120); } /* timer 2, an eighth of the clock */
/* how many turns of a loop without any hardware access until `ticks` changes */
static u32 turns(void) { u32 n; for (n = 0; n < 60000 && !ticks; n++) {} return n; }

__asm__(".text\n.set push\n.set noreorder\n.globl store8\nstore8:\njr $31\nsb $5, 0($4)\n.globl store16\nstore16:\njr $31\nsh $5, 0($4)\n.set pop\n");
void store8(u32 address, u32 value); void store16(u32 address, u32 value);
/* SWL and SWR: part of a register into part of a word, by where the address lies in it */
__asm__(".text\n.set push\n.set noreorder\n.globl left_part\nleft_part:\njr $31\nswl $5, 0($4)\n.globl right_part\nright_part:\njr $31\nswr $5, 0($4)\n.set pop\n");
void left_part(u32 address, u32 value); void right_part(u32 address, u32 value);
int main(void)
{
    static u32 word = 77, back[4];
    u32 n, t, all;
    RESULTS[0] = 0;
    ticks = blanks = 0;
    gpu_start();
    for (n = 0, t = 0; n < 5; n++) t += RUN(p0, n) + RUN(p1, n) + RUN(p2, n) + RUN(p3, n) + RUN(p4, n);
    put(t); /* 5 * 1500 + 25 * 2 */
    /* changed by the processor: a word, a byte, through the uncached address, at the end of memory's first copy */
    p0[0] = LI(1); cache_empty(); put(RUN(p0, 10));
    R8((u32)p0) = 2; cache_empty(); put(RUN(p0, 10));
    R32((u32)p0 | 0x20000000) = LI(3); cache_empty(); put(RUN(p0, 10));
    R32((u32)p0 + 0x200000) = LI(4); cache_empty(); put(RUN(p0, 10));
    p0[2] = 0x00821023; cache_empty(); put(RUN(p0, 10)); /* (subu $2, $4, $2: not the first word) */
    p0[0] = LI(100); p0[2] = 0x00441021; cache_empty(); put(RUN(p0, 10)); /* as it was */
    put(RUN(p1, 10));
    /* changed by DMA: the picture chip gives back what it was sent */
    gpu_ready(); GP0 = 0x01000000; GP0 = 0xA0000000; GP0 = 0; GP0 = 1u << 16 | 8;
    GP0 = LI(5); GP0 = p2[1]; GP0 = p2[2]; GP0 = 0;
    gpu_ready(); GP0 = 0x01000000; GP0 = 0xC0000000; GP0 = 0; GP0 = 1u << 16 | 8; while (!(GP1 & 1u << 27)) {}
    GP1 = 0x04000003; R32(0x1F8010F0) |= 0x800; R32(0x1F8010A0) = (u32)p2 & 0xFFFFFF; R32(0x1F8010A4) = 1u << 16 | 4; R32(0x1F8010A8) = 0x01000200;
    while (R32(0x1F8010A8) & 1u << 24) {}
    GP1 = 0x04000000; cache_empty(); put(RUN(p2, 10));
    /* and by the channel that clears a drawing list, from p3's last word down: its neighbours stay */
    R32(0x1F8010F0) |= 0x8000000; R32(0x1F8010E0) = ((u32)p3 + 12) & 0xFFFFFF; R32(0x1F8010E4) = 4; R32(0x1F8010E8) = 0x11000002;
    while (R32(0x1F8010E8) & 1u << 24) {}
    put(p3[0]); put(RUN(p4, 10));
    /* the processor stands still until that is done: what lies right behind the start, in the same block, already sees the list, and
     * what it writes stays */
    {
        static volatile u32 list[200], long_list[2000];
        volatile u32* const dma = (volatile u32*)0x1F8010E0;
        u32 first, middle, last;
        for (n = 0; n < 200; n++) list[n] = 0x55;
        dma[0] = (u32)&list[199] & 0xFFFFFF; dma[1] = 200;
        dma[2] = 0x11000002; first = list[199]; middle = list[100]; last = list[0]; list[50] = 7;
        put(first - ((u32)&list[198] & 0xFFFFFF)); put(middle - ((u32)&list[99] & 0xFFFFFF)); put(last); put(dma[2] & 1u << 24); put(list[50]);
        /* longer ones one after another, so that a picture ends in the middle of one */
        for (n = 0, t = 0; n < 800; n++) { long_list[0] = 0x55; dma[0] = (u32)&long_list[1999] & 0xFFFFFF; dma[1] = 2000; dma[2] = 0x11000002; t += long_list[0] != 0xFFFFFF; }
        put(t);
    }
    p3[0] = LI(6); p3[1] = p4[1]; p3[2] = p4[2]; p3[3] = 0; cache_empty(); put(RUN(p3, 10));
    /* code made from nothing */
    back[0] = LI(7); back[1] = p4[1]; back[2] = p4[2]; back[3] = 0; cache_empty(); put(RUN(back, 10));
    put(late_load(&word));
    { static const u32 two[2] = { 0x1234, 0x5678 }; put(late_values(two)); }
    lost_store(&word, 1); cache_empty(); put(word);
    /* an interrupt that a store brings nearer, and one that a store lets through, come at once and not when something else happens */
    interrupts_on(0x20);
    for (n = 0, all = 0; n < 8; n++) { ticks = 0; R16(0x1F801118) = 100; R16(0x1F801114) = 0x0018; if ((t = turns()) > all) all = t; }
    put(all < 60);
    for (n = 0, all = 0; n < 8; n++)
    {
        I_MASK = 0; R16(0x1F801118) = 100; R16(0x1F801114) = 0x0018; for (t = 0; t < 200; t++) __asm__ volatile("nop");
        ticks = 0; I_MASK = 0x20; if ((t = turns()) > all) all = t;
    }
    put(all < 5);
    /* the clock over four pictures: 564480 cycles each, about */
    R16(0x1F801124) = 0x0200; I_MASK = 1;
    n = blanks; while (blanks == n) {}
    for (all = 0, n = blanks, t = clock8(); blanks < n + 4; ) { const u32 now = clock8(); all += (now - t) & 0xFFFF; t = now; }
    I_MASK = 0;
    put(all / 4 > 70300 && all / 4 < 70800);
    /* the geometry chip makes whoever wants its answer wait: 200 times 23 cycles, some of which overlap */
    { u32 status; __asm__ volatile("mfc0 %0, $12\nnop" : "=r"(status)); __asm__ volatile("mtc0 %0, $12\nnop\nnop\nnop" : : "r"(status | 1u << 30)); }
    t = clock8();
    for (n = 0; n < 200; n++) __asm__ volatile(".word 0x4A280030\n.word 0x4808F800\nnop\nnop" : : : "$8"); /* RTPT, then a register of its */
    t = (clock8() - t) & 0xFFFF;
    put(t * 8 > 200 * 20 && t * 8 < 200 * 60);
    /* a byte or half a word written to a hardware register that doesn't look at the size: the whole register arrives. Memory takes its part */
    R32(0x1F801080) = 0; store8(0x1F801080, 0x12345678); put(R32(0x1F801080)); R32(0x1F801080) = 0; store16(0x1F801080, 0x12345678); put(R32(0x1F801080));
    store8(0x1F801128, 0x12345678); put(R16(0x1F801128));
    word = 0; store8((u32)&word, 0x12345678); put(word); store16((u32)&word, 0x12345678); put(word); R32(0x1F800010) = 0; store8(0x1F800010, 0x12345678); put(R32(0x1F800010));
    for (n = 0; n < 8; n++)
    {
        volatile u32* const w = n < 4 ? &word : (volatile u32*)0x1F800010;
        *w = 0xAABBCCDD; left_part((u32)w + (n & 3), 0x12345678); put(*w); *w = 0xAABBCCDD; right_part((u32)w + (n & 3), 0x12345678); put(*w);
    }
    end();
}
