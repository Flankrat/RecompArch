/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Reads sectors of the disc through the drive's registers: the volume's name, then a file's bytes by DMA. */
#include "console.h"
__asm__(".section .start,\"ax\",@progbits\n.globl _start\n_start:\nj main\nnop\n.text\n");
void on_interrupt(void) {}
#define INDEX R8(0x1F801800)
static u8 answer[16];
/* waits for the drive's next answer: its kind (1 data, 2 done, 3 taken, 5 error) */
static u32 wait(void)
{
    u32 kind, n = 0;
    INDEX = 1;
    while (!(kind = R8(0x1F801803) & 7)) {}
    while (R8(0x1F801800) & 0x20) { const u8 b = R8(0x1F801801); if (n < 16) answer[n++] = b; }
    INDEX = 1; R8(0x1F801803) = 0x07; /* seen */
    INDEX = 0;
    return kind;
}
static u32 command(u32 c, u32 count, u32 a, u32 b, u32 d)
{
    INDEX = 0;
    while (R8(0x1F801800) & 0x80) {}
    if (count > 0) R8(0x1F801802) = (u8)a;
    if (count > 1) R8(0x1F801802) = (u8)b;
    if (count > 2) R8(0x1F801802) = (u8)d;
    R8(0x1F801801) = (u8)c;
    return wait();
}
static u32 bcd(u32 v) { return v / 10 << 4 | v % 10; }
static u32 data[512];
static u32 read(u32 sector)
{
    const u32 at = sector + 150;
    u32 kind;
    command(0x02, 3, bcd(at / 4500), bcd(at / 75 % 60), bcd(at % 75));
    command(0x06, 0, 0, 0, 0);
    kind = wait();
    INDEX = 0; R8(0x1F801803) = 0x80;       /* the data, please */
    while (!(R8(0x1F801800) & 0x40)) {}
    R32(0x1F8010F0) |= 0x8000;              /* DMA channel 3 */
    R32(0x1F8010B0) = (u32)data & 0x1FFFFF; R32(0x1F8010B4) = 0x00010200; R32(0x1F8010B8) = 0x11000000;
    while (R32(0x1F8010B8) & 1u << 24) {}
    INDEX = 0; R8(0x1F801803) = 0;
    command(0x09, 0, 0, 0, 0); wait();      /* pause */
    return kind;
}
int main(void)
{
    u32 n, sum = 0;
    RESULTS[0] = 0;
    INDEX = 1; R8(0x1F801802) = 0x1F; R8(0x1F801803) = 0x1F; INDEX = 0;
    put(command(0x01, 0, 0, 0, 0)); put(answer[0] & 0xEF);
    put(command(0x0A, 0, 0, 0, 0)); put(wait());
    /* which disc is it? A PlayStation disc's letters, or "not licensed" (error 5): then the drive reads no data of it */
    put(command(0x1A, 0, 0, 0, 0)); n = wait(); put(n); put(answer[1] & 0x80);
    if (n == 5) end();
    put(answer[4] << 24 | answer[5] << 16 | answer[6] << 8 | answer[7]);
    put(command(0x0E, 1, 0x80, 0, 0));      /* double speed, 2048 bytes a sector */
    put(read(16)); put(data[0]); put(data[10]);
    for (n = 0; n < 3; n++) { u32 k; put(read(FILE_AT + n)); for (k = 0; k < 512; k++) sum = sum * 31 + data[k]; }
    put(sum);
    end();
}
