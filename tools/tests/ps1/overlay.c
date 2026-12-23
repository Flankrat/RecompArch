/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Code loaded over code, as games do it: three parts take turns at one address, read from the disc by DMA. The compiler has seen
 * two of them; the third must run all the same. The second is shorter, so the end of the first stays behind it. */
#include "drive.h"
#include "calls.h"
#include "overlay.h"
__asm__(".section .start,\"ax\",@progbits\n.globl _start\n_start:\nj main\nnop\n.text\n");
void on_interrupt(void) {}
CALL(sys_flush, 0xA0, 0x44); CALL(sys_open, 0xB0, 0x08); CALL(sys_enable, 0xB0, 0x0C);
static u32 loads;
static u32 shared(u32 x) { return x * 2 + 1; }
static void load(u32 part)
{
    u32 n;
    for (n = 0; n < PART_SECTORS; n++) if (read_sector(PARTS_AT + part * PART_SECTORS + n, (u32*)(PART_BASE + 2048 * n)) != 1) put(0xBAD00000 | part);
    sys_flush();
    loads++;
}
int main(void)
{
    const Part* const part = (const Part*)PART_BASE;
    u32 n, turn;
    RESULTS[0] = 0;
    loads = 0;
    drive_on();
    command(0x0A, 0, 0, 0, 0); wait();
    command(0x0E, 1, 0x80, 0, 0);
    /* while a part's code runs, others change places several times */
    for (turn = 0; turn < 2; turn++)
        for (n = 0; n < 3; n++)
        {
            load(n);
            put(part->id); put(part->work(10, shared)); put(part->table(turn + 1));
        }
    /* the first again, then only its first sector replaced by the second's: what lies behind still is the first's */
    load(0);
    n = part->far_away;
    put(((u32 (*)(u32))n)(5));
    if (read_sector(PARTS_AT + PART_SECTORS, (u32*)PART_BASE) != 1) put(0xBAD);
    sys_flush();
    put(part->id); put(((u32 (*)(u32))n)(5));
    /* a part's function changed in place */
    { u32* const w = (u32*)n; const u32 old = w[0]; w[0] = 0x03E00008; w[1] = 0x24020063; sys_flush(); put(((u32 (*)(u32))n)(5)); w[0] = old; }
    put(loads);
    end();
}
