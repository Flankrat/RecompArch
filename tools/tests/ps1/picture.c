/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Draws with every kind of command, reads some pixels back, leaves the picture on the screen. */
#include "console.h"
#ifdef __mips__
__asm__(".section .start,\"ax\",@progbits\n.globl _start\n_start:\nj main\nnop\n.text\n");
#endif
void on_interrupt(void) {}
static void vertex(u32 c, int x, int y) { GP0 = c; GP0 = (u32)y << 16 | (u32)(x & 0xFFFF); }
int main(void)
{
    static u16 texture[16 * 16];
    u32 n;
    RESULTS[0] = 0;
    gpu_start();
    fill(0x402000, 0, 0, 320, 240);
    gpu_ready(); vertex(0x300000FF, 160, 20); vertex(0x0000FF00, 60, 200); vertex(0x00FF0000, 260, 200); /* shaded triangle */
    gpu_ready(); GP0 = 0x60FFFFFF; GP0 = 10u << 16 | 10; GP0 = 20u << 16 | 40;                          /* rectangle */
    gpu_ready(); GP0 = 0x62FFFFFF; GP0 = 100u << 16 | 120; GP0 = 40u << 16 | 80;                         /* half see-through */
    gpu_ready(); GP0 = 0x4000FFFF; GP0 = 220u << 16 | 10; GP0 = 230u << 16 | 300;                        /* line */
    for (n = 0; n < 256; n++) texture[n] = (n / 16 + n) % 4 ? (u16)(0x8000 | n * 97) : 0;                 /* 0: a hole */
    gpu_ready(); GP0 = 0x01000000; GP0 = 0xA0000000; GP0 = 0u << 16 | 640; GP0 = 16u << 16 | 16;
    for (n = 0; n < 128; n++) GP0 = texture[2 * n] | (u32)texture[2 * n + 1] << 16;
    gpu_ready(); GP0 = 0xE100050Au;                                                                     /* 15 bit texture at 640,0 */
    GP0 = 0x65808080; GP0 = 30u << 16 | 250; GP0 = 0; GP0 = 16u << 16 | 16;
    gpu_ready(); GP0 = 0x80000000; GP0 = 0; GP0 = 200u << 16 | 20; GP0 = 30u << 16 | 60;                 /* copy */
    put(pixels(0, 0)); put(pixels(20, 15)); put(pixels(160, 60)); put(pixels(150, 120)); put(pixels(250, 31));
    put(pixels(30, 205)); put(pixels(100, 223)); put(pixels(260, 40));
    end();
}
