/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Code loaded over other code, as nearly every PlayStation game does it. Built four times by
 * test_mips_programs.py: OVERLAY=0 the main program, 1-3 three overlays that all run at
 * 0x80040000. The main program copies one there and calls it, again and again. */
#include <stdint.h>

#define OUT ((volatile uint32_t*)0x801F0000)
#define PLACE 0x80040000u
#define STORE(n) (0x80060000u + (n) * 0x10000u) /* where the test puts overlay n's bytes */
#define SIZE 0x400u

#if OVERLAY == 0
void __attribute__((section(".start"))) _start(void)
{
    uint32_t round, i, x = 1;
    for (round = 0; round < 12; round++)
    {
        const volatile uint32_t* from = (const volatile uint32_t*)STORE(round * 5 % 3 + 1);
        volatile uint32_t* to = (volatile uint32_t*)PLACE;
        for (i = 0; i < SIZE / 4; i++) to[i] = from[i];
        for (i = 0; i < 40; i++) x = ((uint32_t (*)(uint32_t))PLACE)(x);
        OUT[1 + round] = x;
    }
    OUT[0] = round;
    __asm__ volatile("break");
}
#else
__attribute__((noinline)) static uint32_t inner(uint32_t x) { return (x ^ OVERLAY * 0x1111u) + (x >> 3); }
uint32_t __attribute__((section(".start"))) _start(uint32_t x)
{
    uint32_t i;
    for (i = 0; i < 5 + OVERLAY; i++) x = inner(x) * (2 * OVERLAY + 1) + i;
    return x;
}
#endif
