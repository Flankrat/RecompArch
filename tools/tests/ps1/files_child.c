/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The program files.c loads from the disc. Started with 1 and 0 (as LoadAndExecute does) it ends the test, else it returns. */
#include "console.h"
__asm__(".section .start,\"ax\",@progbits\n.globl _start\n_start:\nj main\nnop\n.text\n");
void on_interrupt(void) {}
static u32 cleared[4];
int main(u32 a, u32 b)
{
    u32 n, x = 1, stack;
    for (n = 0; n < 200; n++) x = x * 3 + (x >> 7) + a; /* (something for compiled code) */
    __asm__ volatile("move %0, $29" : "=r"(stack));
    put(a << 4 | b); put(x); put(stack >> 16); put(cleared[0]++);
    if (a == 1 && b == 0) end();
    return 0;
}
