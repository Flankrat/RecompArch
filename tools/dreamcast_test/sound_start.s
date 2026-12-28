@ SPDX-License-Identifier: GPL-3.0-or-later
@ sound_start.s: a sound program that expects timer A's fast interrupt to be on already, as the console's start-up leaves
@ it (dc_calls.cpp). Assembled as sound_arm.s says; the words are SOUND_START in main.cpp.
@ 1000: how often timer A's fast interrupt came, 1004: how often one of another level did, 1008: the main loop's count
        .org 0
        b start
        .org 0x1C
        ldr r8, =0x00802880
        mov r9, #0x1000
        ldr r10, [r8, #0x480]           @ 2D00: the level
        and r10, r10, #7
        cmp r10, #2
        addne r9, r9, #4
        ldr r11, [r9]
        add r11, r11, #1
        str r11, [r9]
        mov r10, #0xF6                  @ timer A: again in 10 samples
        str r10, [r8, #0x10]
        mov r10, #0x40                  @ 28A4: seen
        str r10, [r8, #0x24]
        mov r10, #1                     @ 2D04: done
        str r10, [r8, #0x484]
        subs pc, lr, #4
start:  mov r1, #0x1000
        msr cpsr_c, #0x93               @ the fast interrupt on, nothing else set up
loop:   ldr r0, [r1, #8]
        add r0, r0, #1
        str r0, [r1, #8]
        b loop
        .pool
