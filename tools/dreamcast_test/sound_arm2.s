@ SPDX-License-Identifier: GPL-3.0-or-later
@ sound_arm2.s: a second program of our own for the sound processor (ARM7DI), for main.cpp's CheckSoundModes: the
@ registers of other modes (STM/LDM with ^), the saved status word when the mode changes, sound memory's mirror and
@ the reset word written by the sound processor itself. Its words are in main.cpp (SOUND_ARM2); make them again as
@ sound_arm.s's first lines say. What it writes, at 1000 in sound memory:
@   +00 the status word a SWI from user mode saved (D0h)   +04 FIQ mode's own r8 after STM ^ (F8h)
@   +08 the mode after LDM ^ with pc (D3h)   +0C r0 loaded by that LDM (77h)   +10 the word at 7FFFFC (= 1FFFFC)
@   +14 the word at 200000 (= 000000)   +18 bit 0 of 2C00 after the program wrote 1 to it (0)   +1C 99h: the end reached
@   +20 the status word the SWI from FIQ mode saved (D1h)
@   +100..+10C user r8, r9, r13, r14 stored by STM ^ in FIQ mode (18h, 19h, 1Dh, 1Eh)
@   +110..+114 user r8, r9 after LDM ^ in FIQ mode loaded them from +120 (A8h, A9h), stored again by STM ^
@   +118 FIQ mode's r8 after that LDM ^ (F8h)
    .arm
    .text
    .org 0
    b start                     @ 00 reset
    b .                         @ 04
    b swi_seen                  @ 08 SWI
    b .                         @ 0C
    b .                         @ 10
    b .                         @ 14
    b .                         @ 18
    b .                         @ 1C (no fast interrupt is let through here)
start:
    mov r10, #0x1000
    msr cpsr_c, #0xD1           @ FIQ mode: give its own registers values
    mov r8, #0xF8
    mov r9, #0xF9
    mov r13, #0xFD
    mov r14, #0xFE
    mov r10, #0x1000            @ (FIQ mode has its own r10 too)
    msr cpsr_c, #0xD0           @ user mode, interrupts off
    mov r8, #0x18
    mov r9, #0x19
    mov r13, #0x1D
    mov r14, #0x1E
    swi 1                       @ comes back here in user mode
    swi 2                       @ doesn't come back: goes on in supervisor mode at second
idle:
    b idle
swi_seen:
    mrs r0, spsr
    ldr r1, [r14, #-4]
    and r1, r1, #0xFF
    cmp r1, #1
    streq r0, [r10, #0x00]
    moveqs pc, r14              @ back to user mode
    cmp r1, #3
    streq r0, [r10, #0x20]
    beq third_back
second:                         @ supervisor mode; into FIQ mode and look at the user's registers from there
    msr cpsr_c, #0xD1
    mov r0, #0x1100
    stmia r0, {r8, r9, r13, r14}^
    str r8, [r10, #0x04]
    mov r1, #0xA8
    mov r2, #0xA9
    add r3, r10, #0x120
    stmia r3, {r1, r2}
    ldmia r3, {r8, r9}^         @ the user's r8 and r9, not FIQ mode's
    add r3, r10, #0x110
    stmia r3, {r8, r9}^
    str r8, [r10, #0x118]
    swi 3                       @ from FIQ mode: the saved word must say FIQ (D1h)
third_back:                     @ (supervisor mode now)
    msr cpsr_c, #0xD2           @ IRQ mode; LDM ^ with pc returns through SPSR_irq
    mov r1, #0xD3
    msr spsr_cf, r1
    mov sp, #0x1200
    adr r2, after
    str r2, [sp, #4]
    mov r1, #0x77
    str r1, [sp]
    ldmia sp, {r0, pc}^
after:
    mrs r3, cpsr
    str r3, [r10, #0x08]
    str r0, [r10, #0x0C]
    ldr r4, =0x7FFFFC
    ldr r5, [r4]
    str r5, [r10, #0x10]
    ldr r4, =0x200000
    ldr r5, [r4]
    str r5, [r10, #0x14]
    ldr r6, =0x802C00
    mov r7, #1
    str r7, [r6]                @ the program can't hold itself
    ldr r7, [r6]
    and r7, r7, #1
    str r7, [r10, #0x18]
    mov r7, #0x99
    str r7, [r10, #0x1C]
done:
    b done
    .ltorg
