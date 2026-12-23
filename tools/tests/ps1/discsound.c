/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Sound that comes from the disc: compressed sound in data sectors, where a second channel lies between ours and must not be
 * heard, and a sound track. The waves are made by the test (test_ps1_core.py). */
#include "drive.h"
__asm__(".section .start,\"ax\",@progbits\n.globl _start\n_start:\nj main\nnop\n.text\n");
static volatile u32 blanks;
void on_interrupt(void) { if (I_STAT & 1) blanks++; I_STAT = ~1u; }
static void frames(u32 n) { const u32 at = blanks; while (blanks - at < n) {} }
int main(void)
{
    RESULTS[0] = 0;
    blanks = LISTEN = 0;
    R16(0x1F801DAA) = 0xC001;                   /* sound chip on, the disc's sound let in, */
    R32(0x1F801D80) = 0x3FFF3FFF; R32(0x1F801DB0) = 0x40004000; /* half as loud */
    drive_on();
    interrupts_on(1);
    put(command(0x0A, 0, 0, 0, 0)); put(wait());
    put(command(0x0C, 0, 0, 0, 0));             /* not muted */
    put(command(0x0D, 2, 1, 1, 0));             /* only file 1, channel 1 */
    put(command(0x0E, 1, 0x48, 0, 0));          /* single speed, compressed sound, by that filter */
    drive_to(XA_AT);
    put(command(0x1B, 0, 0, 0, 0));
    frames(30); LISTEN = 1; frames(20); LISTEN = 0; frames(1);
    put(command(0x09, 0, 0, 0, 0)); put(wait());
    frames(15); LISTEN = 2; frames(10); LISTEN = 0; frames(1); /* silence again */
    put(command(0x0E, 1, 0x01, 0, 0));
    put(command(0x03, 1, 2, 0, 0));             /* track 2 */
    frames(60); LISTEN = 3; frames(20); LISTEN = 0; frames(1);
    put(command(0x11, 0, 0, 0, 0)); put(answer[0]); put(answer[1]); /* where it is: track 2, index 1 */
    put(command(0x09, 0, 0, 0, 0)); put(wait());
    end();
}
