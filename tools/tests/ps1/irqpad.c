/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Counts vertical blanks and timer interrupts while the program works, and reads both controllers. */
#include "console.h"
__asm__(".section .start,\"ax\",@progbits\n.globl _start\n_start:\nj main\nnop\n.text\n");
static volatile u32 blanks, ticks;
void on_interrupt(void)
{
    const u32 s = I_STAT & I_MASK;
    if (s & 1) blanks++;
    if (s & 1u << 6) ticks++;
    I_STAT = ~s;
}
static u32 swap(u32 v)
{
    u32 n;
    while (!(R16(0x1F801044) & 1)) {}
    R8(0x1F801040) = (u8)v;
    for (n = 0; n < 2000 && !(R16(0x1F801044) & 2); n++) {}
    v = R8(0x1F801040);
    for (n = 0; n < 300; n++) __asm__ volatile("nop"); /* the pad's answer line */
    return v;
}
static u32 pad(u32 port)
{
    u32 a, b, c, d, n;
    R16(0x1F80104A) = 0x40; R16(0x1F801048) = 0x0D; R16(0x1F80104E) = 0x88; R16(0x1F80104A) = (u16)(0x1003 | port << 13);
    for (n = 0; n < 200; n++) __asm__ volatile("nop");
    swap(0x01); a = swap(0x42); b = swap(0); c = swap(0); d = swap(0);
    R16(0x1F80104A) = 0;
    return a << 24 | b << 16 | c << 8 | d;
}
int main(void)
{
    u32 x = 1, turns = 0, seen, second[6];
    RESULTS[0] = 0;
    blanks = ticks = 0;
    gpu_start();
    R16(0x1F801128) = 10000; R16(0x1F801124) = 0x0258; /* timer 2: every 10000 / 8 of the clock, again and again */
    interrupts_on(1 | 1u << 6);
    for (seen = 0; seen < 5; )
    {
        if (blanks != seen) { seen = blanks; put(pad(0)); second[seen] = pad(1); }
        x = x * 1664525u + 1013904223u; turns++;
    }
    I_MASK = 0;
    put(blanks);
    put(ticks);               /* one every 80000 cycles, a field has 564480 */
    put(turns > 10000);
    /* the work wasn't disturbed: the same number of turns gives the same x */
    { u32 y = 1, n; for (n = 0; n < turns; n++) y = y * 1664525u + 1013904223u; put(x == y); }
    for (seen = 1; seen < 6; seen++) put(second[seen]);
    end();
}
