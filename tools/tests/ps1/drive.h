/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The disc drive by its registers (public documents), for the test programs that use it. */
#ifndef DRIVE_H
#define DRIVE_H
#include "console.h"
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
/* the drive's answers shall set their flags (they ask for no interrupt: I_MASK decides that) */
static void drive_on(void) { INDEX = 1; R8(0x1F801802) = 0x1F; R8(0x1F801803) = 0x1F; INDEX = 0; }
static void drive_to(u32 sector) { const u32 at = sector + 150; command(0x02, 3, bcd(at / 4500), bcd(at / 75 % 60), bcd(at % 75)); }
/* one sector of 2048 bytes by DMA; what the drive said (1: data) */
static u32 read_sector(u32 sector, u32* to)
{
    u32 kind;
    drive_to(sector);
    command(0x06, 0, 0, 0, 0);
    kind = wait();
    INDEX = 0; R8(0x1F801803) = 0x80;       /* the data, please */
    while (!(R8(0x1F801800) & 0x40)) {}
    R32(0x1F8010F0) |= 0x8000;              /* DMA channel 3 */
    R32(0x1F8010B0) = (u32)to & 0x1FFFFF; R32(0x1F8010B4) = 0x00010200; R32(0x1F8010B8) = 0x11000000;
    while (R32(0x1F8010B8) & 1u << 24) {}
    INDEX = 0; R8(0x1F801803) = 0;
    command(0x09, 0, 0, 0, 0); wait();      /* pause */
    return kind;
}
#endif
