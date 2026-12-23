/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The sound chip by its registers (public documents): its memory written and read back by the processor and by DMA, two voices
 * with waves of our own (one on the left, one an octave lower on the right), envelopes, end marks, the interrupt at an address.
 * The test measures what comes out. */
#include "console.h"
__asm__(".section .start,\"ax\",@progbits\n.globl _start\n_start:\nj main\nnop\n.text\n");
static volatile u32 reached, blanks;
#define SPU(n) R16(0x1F801C00 + (n))
#define VOICE(v, n) SPU(16 * (v) + (n))
enum { LEFT = 0, RIGHT = 2, PITCH = 4, START = 6, ENVELOPE = 8, NOW = 12, REPEAT = 14 };
#define CONTROL SPU(0x1AA)
void on_interrupt(void)
{
    const u32 due = I_STAT & I_MASK;
    if (due & 1) blanks++;
    if (due & 0x200) { reached++; CONTROL &= ~0x40; } /* (its bit off: taken back at the chip) */
    I_STAT = ~due;
}
static void frames(u32 n) { const u32 at = blanks; while (blanks - at < n) {} }
static void settle(u16 want) { while ((SPU(0x1AE) & 0x3F) != (want & 0x3F)) {} }
static void mode(u16 bits) { CONTROL = (CONTROL & ~0x30) | bits; settle(CONTROL); }
/* by hand: 32 halfwords at most, then the chip takes them */
static void by_hand(u32 to, const u16* from, u32 count)
{
    mode(0); SPU(0x1AC) = 4; SPU(0x1A6) = (u16)(to / 8);
    while (count)
    {
        u32 n = count > 32 ? 32 : count;
        count -= n;
        while (n--) SPU(0x1A8) = *from++;
        CONTROL = (CONTROL & ~0x30) | 0x10; while (SPU(0x1AE) & 0x400) {}
    }
    mode(0);
}
static void by_dma(u32 address, u32* memory, u32 blocks, int read)
{
    mode(0); SPU(0x1A6) = (u16)(address / 8); mode(read ? 0x30 : 0x20);
    R32(0x1F8010F0) |= 0x80000; R32(0x1F8010C0) = (u32)memory & 0xFFFFFF; R32(0x1F8010C4) = blocks << 16 | 16;
    R32(0x1F8010C8) = read ? 0x01000200 : 0x01000201;
    while (R32(0x1F8010C8) & 1u << 24) {}
    mode(0);
}
/* one block: 28 samples, 14 up and 14 down, as loud as `level` (0 to 7) says; it repeats itself */
static void wave(u8* b, u32 level)
{
    const u32 up = level, down = 16 - level;
    u32 n;
    b[0] = 0; b[1] = 7; /* no filter, loudest; loop starts here, ends here, goes on */
    for (n = 0; n < 7; n++) b[2 + n] = (u8)(up | up << 4);
    for (; n < 14; n++) b[2 + n] = (u8)(down | down << 4);
}
int main(void)
{
    static u32 block[16], back[16];
    u32 n, bad = 0;
    RESULTS[0] = 0;
    reached = blanks = LISTEN = 0;
    CONTROL = 0xC000; settle(0); /* on, not muted */
    R32(0x1F801D80) = 0; R32(0x1F801D8C) = 0xFFFFFF; /* silence; every voice let go */
    R32(0x1F801D90) = 0; R32(0x1F801D94) = 0; R32(0x1F801D98) = 0;
    for (n = 0; n < 24; n++) { VOICE(n, LEFT) = 0; VOICE(n, RIGHT) = 0; }
    /* 32-bit accesses reach both halves */
    R32(0x1F801C10) = 0x12340567; put(VOICE(1, LEFT)); put(VOICE(1, RIGHT)); put(R32(0x1F801C10)); R32(0x1F801C10) = 0;
    wave((u8*)block, 7); wave((u8*)block + 16, 7);
    for (n = 8; n < 16; n++) block[n] = 0x01010101 * n;
    by_hand(0x2000, (u16*)block, 32); by_dma(0x2000, back, 1, 1); for (n = 0; n < 16; n++) bad += back[n] != block[n];
    put(bad);
    for (n = 8; n < 16; n++) block[n] = ~block[n];
    by_dma(0x3000, block, 1, 0); by_dma(0x3000, back, 1, 1); for (n = 0; n < 16; n++) bad += back[n] != block[n];
    put(bad);
    interrupts_on(1);
    /* the left voice: a quarter of full, 44100 / 28 waves a second; the right: an eighth, half as fast */
    VOICE(0, LEFT) = 0x1000; VOICE(0, RIGHT) = 0; VOICE(0, PITCH) = 0x1000; VOICE(0, START) = 0x2000 / 8;
    VOICE(1, LEFT) = 0; VOICE(1, RIGHT) = 0x0800; VOICE(1, PITCH) = 0x0800; VOICE(1, START) = 0x3000 / 8;
    /* attack at once, no decay, holds the full level; when let go it falls at once */
    for (n = 0; n < 2; n++) { VOICE(n, ENVELOPE) = 0x000F; VOICE(n, ENVELOPE + 2) = 0x0000; }
    SPU(0x180) = 0x3FFF; SPU(0x182) = 0x3FFF;
    put(VOICE(0, NOW));
    R32(0x1F801D88) = 3; frames(2);
    put(VOICE(0, NOW) > 0x7F00); put(VOICE(1, NOW) > 0x7F00); put(SPU(0x19C) & 3); /* both have come round */
    /* the interrupt when a voice reads its block */
    SPU(0x1A4) = 0x3000 / 8; CONTROL |= 0x40; I_MASK = 0x201; frames(1); put(reached);
    I_MASK = 1; frames(2); LISTEN = 1; frames(20); LISTEN = 0; frames(1);
    R32(0x1F801D8C) = 1; frames(2); put(VOICE(0, NOW)); put(VOICE(1, NOW) > 0x7F00);
    end();
}
