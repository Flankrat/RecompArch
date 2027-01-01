/* SPDX-License-Identifier: GPL-3.0-or-later */
/* More of the console's system calls: both controllers, all three timers, threads and interrupts that keep the multiplier's
 * registers, jumps that keep the global pointer, the heap's edges, drawing by calls. */
#include "console.h"
#include "calls.h"
__asm__(".section .start,\"ax\",@progbits\n.globl _start\n_start:\nj main\nnop\n.text\n");
void on_interrupt(void) {}
CALL(sys_setjmp, 0xA0, 0x13); CALL(sys_longjmp, 0xA0, 0x14); CALL(sys_malloc, 0xA0, 0x33); CALL(sys_heap, 0xA0, 0x39);
CALL(sys_dw, 0xA0, 0x46); CALL(sys_send, 0xA0, 0x47); CALL(sys_cwp, 0xA0, 0x4A); CALL(sys_list, 0xA0, 0x4B);
CALL(sys_settimer, 0xB0, 0x02); CALL(sys_starttimer, 0xB0, 0x04); CALL(sys_stoptimer, 0xB0, 0x05); CALL(sys_open, 0xB0, 0x08); CALL(sys_wait, 0xB0, 0x0A); CALL(sys_enable, 0xB0, 0x0C);
CALL(sys_openth, 0xB0, 0x0E); CALL(sys_changeth, 0xB0, 0x10); CALL(sys_initpad, 0xB0, 0x12); CALL(sys_startpad, 0xB0, 0x13); CALL(sys_stoppad, 0xB0, 0x14);
static volatile u32 count[3];
static volatile u32 product;
static int tick0(void) { count[0]++; product = product * 3u + 1u; __asm__ volatile("li $8, 0x1234\nmult $8, $8" : : : "$8", "hi", "lo"); return 0; }
static int tick1(void) { count[1]++; return 0; }
static int tick2(void) { count[2]++; return 0; }
static int (*const tick[3])(void) = { tick0, tick1, tick2 };
static u32 stack[256];
u32 jump[12]; /* (the assembly below names it) */
static u8 pads[2][34];
static void other(void) { for (;;) { __asm__ volatile("li $8, 77\nmult $8, $8" : : : "$8", "hi", "lo"); sys_changeth(0xFF000000); } }
/* multiplies, lets others work (a loop, or another thread), and only then looks: HI ^ LO */
extern u32 keeps(u32 a, u32 b, u32 turns, u32 thread);
__asm__(".text\n.set push\n.set noreorder\n.globl keeps\nkeeps:\naddiu $29, $29, -32\nsw $31, 28($29)\nmultu $4, $5\n1: addiu $6, $6, -1\nbgtz $6, 1b\nnop\n"
        "beqz $7, 2f\nnop\nmove $4, $7\njal sys_changeth\nnop\n2: mfhi $2\nmflo $3\nlw $31, 28($29)\nxor $2, $2, $3\njr $31\naddiu $29, $29, 32\n.set pop\n");
/* a jump back must bring the global pointer along */
extern u32 pointer(void);
__asm__(".text\n.set push\n.set noreorder\n.globl pointer\npointer:\naddiu $29, $29, -32\nsw $31, 28($29)\nsw $28, 24($29)\nli $28, 0x4321\nla $4, jump\njal sys_setjmp\nnop\n"
        "bnez $2, 1f\nnop\nli $28, 1\nla $4, jump\njal sys_longjmp\nli $5, 9\n1: move $2, $28\nlw $31, 28($29)\nlw $28, 24($29)\njr $31\naddiu $29, $29, 32\n.set pop\n");
int main(void)
{
    static u32 picture[8 * 8], list[5];
    u32 n, a, b, want;
    int e;
    RESULTS[0] = 0;
    count[0] = count[1] = count[2] = product = 0;
    put(pointer());
    /* the drive's answer comes as an interrupt, though the program never enabled that in the drive (games count on it) */
    R8(0x1F801800) = 0; R32(0x1F801070) = ~4u; R8(0x1F801801) = 0x01;
    for (n = 0; n < 200000 && !(R32(0x1F801070) & 4); n++) {}
    put(R32(0x1F801070) >> 2 & 1); R8(0x1F801800) = 1; R8(0x1F801803) = 0x1F; R8(0x1F801800) = 0; R32(0x1F801070) = ~4u;
    /* 5 bytes take 8, and what doesn't fit isn't given */
    sys_heap(0x80100000, 0x100); a = sys_malloc(5); b = sys_malloc(4); put(b - a); put(sys_malloc(0xF0)); put(sys_malloc(1) != 0);
    /* each timer by the system: the clock up to 5000, again and again */
    for (n = 0; n < 3; n++)
    {
        sys_enable(sys_open(0xF2000000 + n, 2, 0x1000, tick[n]));
        sys_settimer(0xF2000000 + n, 5000, 0x1000); R16(0x1F801104 + 16 * n) = 0x0058; sys_starttimer(0xF2000000 + n);
    }
    unlock();
    want = keeps(0x12345678, 0x9ABCDEF0, 1, 0); b = 0;
    for (n = 0; n < 20; n++) b += keeps(0x12345678, 0x9ABCDEF0, 3000, 0) != want;
    lock();
    put(want); put(b); put(count[0] > 15 && count[1] > 15 && count[2] > 15); put(count[0] < 60 && count[1] < 60 && count[2] < 60);
    for (n = 0; n < 3; n++) sys_stoptimer(0xF2000000 + n);
    b = sys_openth(other, stack + 250, 0); put(keeps(0x12345678, 0x9ABCDEF0, 1, b) == want);
    /* both controllers: the test presses frame * 111h on the first and frame * 1003h on the second */
    sys_initpad(pads[0], 34, pads[1], 34); sys_startpad(); e = sys_open(0xF2000003, 2, 0x2000, 0); sys_enable(e); unlock();
    for (n = 0; n < 3; n++) sys_wait(e);
    lock();
    a = (pads[0][2] | pads[0][3] << 8) ^ 0xFFFF; b = (pads[1][2] | pads[1][3] << 8) ^ 0xFFFF;
    put(pads[1][0] << 8 | pads[1][1]); put(a != 0 && a % 0x111 == 0); put(b == a / 0x111 * 0x1003); sys_stoppad();
    /* pictures: by the processor and by DMA, all of them; a command with its words; a list */
    gpu_start(); fill(0, 0, 0, 320, 240);
    for (n = 0; n < 64; n++) picture[n] = 0x00010002 * (n + 1);
    gpu_ready(); sys_dw(100, 50, 16, 8, picture); put(pixels(100, 50)); put(pixels(114, 57));
    gpu_ready(); sys_send(200, 60, 16, 8, picture); for (n = 0; n < 3000; n++) __asm__ volatile("nop"); put(pixels(214, 67));
    { static const u32 box[3] = { 0x600000F8, 10u << 16 | 10, 4u << 16 | 4 }; gpu_ready(); sys_cwp(box, 3); put(pixels(12, 12)); }
    list[0] = 0x03FFFFFF; list[1] = 0x6000F800; list[2] = 100u << 16 | 10; list[3] = 4u << 16 | 4;
    gpu_ready(); sys_list(list); for (n = 0; n < 3000; n++) __asm__ volatile("nop"); put(pixels(12, 102));
    end();
}
