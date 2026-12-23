/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Reads sectors of the disc through the drive's registers: the volume's name, then a file's bytes by DMA. */
#include "drive.h"
__asm__(".section .start,\"ax\",@progbits\n.globl _start\n_start:\nj main\nnop\n.text\n");
void on_interrupt(void) {}
static u32 data[512];
static u32 read(u32 sector) { return read_sector(sector, data); }
int main(void)
{
    u32 n, sum = 0;
    RESULTS[0] = 0;
    drive_on();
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
