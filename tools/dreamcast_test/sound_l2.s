@ SPDX-License-Identifier: GPL-3.0-or-later
@ sound_l2.s: a program of our own for the sound processor (ARM7DI), for main.cpp's CheckSoundSecondSource. Two fast-interrupt
@ sources pending at once (timers A and B over FF in the same sample, levels 1 and 2). The handler counts its entries at 1000,
@ keeps each level at 1004.., clears its own source (28A4) and then says done (2D04), the order KallistiOS's driver uses.
@ Its words are in main.cpp (SOUND_L2); make them again as sound_arm.s's first lines say.
    .arm
    .text
    .org 0
    b start
    b .
    b .
    b .
    b .
    b .
    b .
fiq:                            @ 1C
    ldr r8, =0x00802D00
    ldr r9, [r8]
    and r9, r9, #7              @ the level asked for
    mov r10, #0x1000
    ldr r11, [r10]
    add r12, r10, r11, lsl #2
    str r9, [r12, #4]
    add r11, r11, #1
    str r11, [r10]
    cmp r9, #1
    moveq r11, #0x40            @ level 1: timer A
    movne r11, #0x80            @ else timer B
    ldr r12, =0x008028A4
    str r11, [r12]              @ clear that source
    mov r11, #1
    str r11, [r8, #4]           @ 2D04: done
    subs pc, lr, #4
start:
    ldr r0, =0x00802800
    mov r1, #0x40
    str r1, [r0, #0xA8]         @ SCILV0: source 6 (timer A) -> level bit 0
    mov r1, #0x80
    str r1, [r0, #0xAC]         @ SCILV1: source 7 (timer B) -> level bit 1
    mov r1, #0
    str r1, [r0, #0xB0]         @ SCILV2
    ldr r1, =0x7FF
    str r1, [r0, #0xA4]         @ nothing pending
    mov r1, #0xC0
    str r1, [r0, #0x9C]         @ SCIEB: timers A and B
    mov r1, #0xF0
    mov r2, #0xF0
    add r3, r0, #0x90
    stmia r3, {r1, r2}          @ 2890, 2894 = F0 in one instruction: both over FF in the same sample
    msr cpsr_c, #0x93           @ supervisor, IRQ off, FIQ on
idle:
    b idle
    .ltorg
