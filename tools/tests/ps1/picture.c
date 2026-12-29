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
    static const u8 BLOCKS[5] = { 1, 4, 5, 8, 16 };
    static u32 shapes[6 * 5], many[128], packet[2], more[24];
    u32 n, k, right;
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
    /* six four-cornered shapes on top of each other by DMA, a word at a time: the drawing chip asks for the next one as long as its
     * FIFO has room (GP1(04h) = 1), also when half of a shape is drawn */
    for (n = 0; n < 6; n++)
    {
        u32* s = shapes + 5 * n;
        s[0] = 0x28000000u | (n == 5 ? 0xFF00FF : n * 40); s[1] = 100u << 16 | 270; s[2] = 100u << 16 | 310; s[3] = 180u << 16 | 270; s[4] = 180u << 16 | 310;
    }
    gpu_ready(); R32(0x1F8010F0) |= 0x800; GP1 = 0x04000001;
    R32(0x1F8010A0) = (u32)shapes; R32(0x1F8010A4) = 30u << 16 | 1; R32(0x1F8010A8) = 0x01000201;
    for (n = 0; n < 100000 && R32(0x1F8010A8) & 1u << 24; n++) {}
    put(R32(0x1F8010A8) & 1u << 24);
    if (n < 100000) { GP1 = 0x04000000; put(pixels(304, 172)); }
    /* twenty-four large shapes, slow to draw, in blocks of several sizes: a block that doesn't fit into what is free of the FIFO
     * waits in the middle, and no word is lost. Each shape's upper left corner stays to be seen */
    for (n = 0; n < 24; n++)
    {
        u32* s = many + 5 * n;
        s[0] = 0x28000000u | (n + 1) * 8; s[1] = 2 * n << 16 | 4 * n; s[2] = 2 * n << 16 | 319; s[3] = 239u << 16 | 4 * n; s[4] = 239u << 16 | 319;
    }
    for (k = 0; k < 5; k++)
    {
        fill(0, 0, 0, 320, 240);
        gpu_ready(); GP1 = 0x04000001;
        R32(0x1F8010A0) = (u32)many; R32(0x1F8010A4) = (BLOCKS[k] == 16 ? 8 : 120u / BLOCKS[k]) << 16 | BLOCKS[k]; R32(0x1F8010A8) = 0x01000201;
        for (n = 0; n < 1000000 && R32(0x1F8010A8) & 1u << 24; n++) {}
        GP1 = 0x04000000;
        for (n = right = 0; n < 24; n++) right += pixels(4 * n, 2 * n) == (n + 1) * 0x10001u;
        put(right);
    }
    /* more than the FIFO holds, sent while a picture is read back: nothing is drawn meanwhile, and the program reads only when the
     * DMA is done. So the DMA doesn't wait for room. What fits is drawn afterwards */
    more[0] = 0x6000FF00; more[1] = 50u << 16 | 200; more[2] = 8u << 16 | 8;
    fill(0x0000FF, 200, 50, 8, 8);
    gpu_ready(); GP0 = 0x01000000; GP0 = 0xC0000000; GP0 = 50u << 16 | 200; GP0 = 1u << 16 | 2;
    while (!(GP1 & 1u << 27)) {}
    GP1 = 0x04000001;
    R32(0x1F8010A0) = (u32)more; R32(0x1F8010A4) = 1u << 16 | 24; R32(0x1F8010A8) = 0x01000201;
    for (n = 0; n < 100000 && R32(0x1F8010A8) & 1u << 24; n++) {}
    put(R32(0x1F8010A8) & 1u << 24); put(GP0); put(pixels(200, 50));
    /* a transfer in one piece doesn't ask the drawing chip: it is over long before the large shape in front of it is drawn */
    for (n = 0; n < 24; n += 3) { more[n] = 0x60000000; more[n + 1] = 0; more[n + 2] = 1u << 16 | 1; }
    gpu_ready(); GP0 = 0x2A404040; GP0 = 0; GP0 = 319; GP0 = 239u << 16; GP0 = 239u << 16 | 319;
    R16(0x1F801124) = 0x0200; R16(0x1F801120) = 0;                                                       /* timer 2: every 8 of the clock */
    R32(0x1F8010A0) = (u32)more; R32(0x1F8010A4) = 24; R32(0x1F8010A8) = 0x11000001;
    for (n = 0; n < 100000 && R32(0x1F8010A8) & 1u << 24; n++) {}
    n = R16(0x1F801120); put(R32(0x1F8010A8) & 1u << 24); put(n < 500);
    for (n = 0; n < 100000 && !(GP1 & 1u << 26) && R16(0x1F801120) < 60000; n++) {}
    put(R16(0x1F801120) > 4000);
    GP1 = 0x01000000; GP1 = 0x04000000;                                                                  /* what didn't fit is thrown away */
    /* a list whose link leads out of memory stops there: the channel says that it has ended, and where */
    packet[0] = 0x01800000u | ((u32)shapes & 0x1FFFFC); packet[1] = 0;
    gpu_ready(); GP1 = 0x04000002; R32(0x1F8010F4) = 0x7F840000;
    R32(0x1F8010A0) = (u32)packet; R32(0x1F8010A4) = 0; R32(0x1F8010A8) = 0x01000401;
    for (n = 0; n < 100000 && R32(0x1F8010A8) & 1u << 24; n++) {}
    put(R32(0x1F8010F4) >> 24 & 0x7F); put(R32(0x1F8010A0) == (0x800000u | ((u32)shapes & 0x1FFFFC)));
    end();
}
