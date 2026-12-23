@ SPDX-License-Identifier: GPL-3.0-or-later
@ sound_l1.s: a small program of our own for the sound processor (ARM7DI), for main.cpp's CheckSoundL1. It waits until the
@ main processor writes 1 to 1000, then enables timer A's interrupt to the main processor itself (28B4 = 40) and writes 1 to
@ 1004. Its words are in main.cpp (SOUND_L1); make them again as sound_arm.s's first lines say.
    .arm
    .text
    ldr r0, =0x802800
    mov r2, #0x1000
wait:
    ldr r1, [r2]                @ until the main processor writes 1 to 1000
    cmp r1, #0
    beq wait
    mov r1, #0x40
    str r1, [r0, #0xB4]         @ 28B4: timer A to the main processor (the sound processor's own write)
    mov r1, #1
    str r1, [r2, #4]            @ 1004 = 1: done
idle:
    b idle
    .ltorg
