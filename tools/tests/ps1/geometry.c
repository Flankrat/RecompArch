/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The geometry coprocessor: turns, projects and colours a few points. The numbers are small enough to check by hand. */
#include "console.h"
__asm__(".section .start,\"ax\",@progbits\n.globl _start\n_start:\nj main\nnop\n.text\n");
void on_interrupt(void) {}
/* (the compiler's assembler takes these for a later processor's: written as words, through register $8) */
#define TO_CTRL(n, v) __asm__ volatile("move $8, %0\n.word 0x48C80000 | " #n " << 11\nnop\nnop" : : "r"((u32)(v)) : "$8")
#define TO_DATA(n, v) __asm__ volatile("move $8, %0\n.word 0x48880000 | " #n " << 11\nnop\nnop" : : "r"((u32)(v)) : "$8")
#define FROM_DATA(n) ({ u32 v_; __asm__ volatile(".word 0x48080000 | " #n " << 11\nnop\nmove %0, $8" : "=r"(v_) : : "$8"); v_; })
#define FROM_CTRL(n) ({ u32 v_; __asm__ volatile(".word 0x48480000 | " #n " << 11\nnop\nmove %0, $8" : "=r"(v_) : : "$8"); v_; })
#define RUN(w) __asm__ volatile("nop\nnop\n.word " #w)
int main(void)
{
    u32 status;
    static const u32 packed[2] = { 200u << 16 | 100u, 1000 };
    static u32 out[2];
    RESULTS[0] = 0;
    __asm__ volatile("mfc0 %0, $12\nnop" : "=r"(status));
    __asm__ volatile("mtc0 %0, $12\nnop\nnop\nnop" : : "r"(status | 1u << 30));
    /* no turn (1.0 = 4096), moved by (10, 20, 1000); the eye 256 in front, the picture's middle at 160, 120 */
    TO_CTRL(0, 4096); TO_CTRL(1, 0); TO_CTRL(2, 4096); TO_CTRL(3, 0); TO_CTRL(4, 4096);
    TO_CTRL(5, 10); TO_CTRL(6, 20); TO_CTRL(7, 1000);
    TO_CTRL(24, 160 << 16); TO_CTRL(25, 120 << 16); TO_CTRL(26, 256);
    TO_DATA(0, 200u << 16 | 100u); TO_DATA(1, 1000);
    RUN(0x4A180001); /* RTPS */
    put(FROM_DATA(25)); put(FROM_DATA(26)); put(FROM_DATA(27)); /* 110, 220, 2000 */
    put(FROM_DATA(19)); put(FROM_DATA(14));                     /* depth 2000; 160 + 110 * 256 / 2000, 120 + 220 * 256 / 2000 */
    put(FROM_CTRL(31));
    /* which way round a triangle lies: (0,0) (100,0) (0,50) */
    TO_DATA(12, 0); TO_DATA(13, 100); TO_DATA(14, 50u << 16);
    RUN(0x4B400006); /* NCLIP */
    put(FROM_DATA(24)); /* 5000 */
    /* loads and stores of its registers */
    __asm__ volatile("lwc2 $0, 0(%0)\nlwc2 $1, 4(%0)\nnop\nnop\nswc2 $0, 0(%1)\nswc2 $1, 4(%1)\nnop" : : "r"(packed), "r"(out) : "memory");
    put(out[0]); put(out[1]);
    TO_DATA(30, 0x00012345); put(FROM_DATA(31)); /* leading zeros: 15 */
    end();
}
