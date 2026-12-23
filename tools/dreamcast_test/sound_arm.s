@ SPDX-License-Identifier: GPL-3.0-or-later
@ sound_arm.s: a program of our own for the Dreamcast's sound processor (ARM7DI), for main.cpp's CheckSound.
@ Its words are in main.cpp (SOUND_ARM); after a change make them again with GNU binutils:
@   arm-none-eabi-as -mcpu=arm7di sound_arm.s -o s.o && arm-none-eabi-objcopy -O binary s.o s.bin
@   python3 -c "import struct,sys; d=open('s.bin','rb').read(); print(', '.join('0x%08X' % w for w in struct.unpack('<%dI' % (len(d)//4), d)))"
@ What it writes, at 1000 in sound memory (the main processor reads it at 00801000):
@   +00 5 + 1: a SWI came back      +04 55h: an undefined instruction came back   +08 22h: supervisor mode's r8
@   +0C the saved status word the SWI saw   +10 counts up all the time   +14 the level 2D00 read in the fast interrupt
@   +18 fast interrupts taken       +1C FIQ mode's own r8 (11h)    +28 every pending bit a fast interrupt saw
@   +2C stays 0 unless the loop's two counters part (an instruction done twice)
@ Timer A: a step every 2 samples from F0, so it overflows 32 samples after it is set, then every 512.
@ Each fast interrupt also asks the main processor for one (MCIPD bit 5).
    .arm
    .text
    .org 0
    b start                     @ 00 reset
    b undefined_seen            @ 04 undefined instruction
    b swi_seen                  @ 08 SWI
    b .                         @ 0C
    b .                         @ 10
    b .                         @ 14
    b .                         @ 18 IRQ (the chip has none)
fiq:                            @ 1C fast interrupt
    ldr r11, [r9, #0x500]       @ 802D00: its level
    str r11, [r10, #0x14]
    ldr r12, [r9, #0xA0]        @ SCIPD: what is pending
    ldr r11, [r10, #0x28]
    orr r11, r11, r12
    str r11, [r10, #0x28]
    str r12, [r9, #0xA4]        @ SCIRE: all of it done
    mov r12, #1
    str r12, [r9, #0x504]       @ 802D04: done with this one
    ldr r12, [r10, #0x18]
    add r12, r12, #1
    str r12, [r10, #0x18]
    mov r12, #0x20
    str r12, [r9, #0xB8]        @ MCIPD bit 5: the main processor's turn
    str r8, [r10, #0x1C]
    subs pc, lr, #4

start:
    mov sp, #0x10000
    msr cpsr_c, #0xD1           @ FIQ mode: its own r8-r12 and stack
    mov sp, #0xF000
    mov r8, #0x11
    ldr r9, =0x802800
    ldr r10, =0x1000
    msr cpsr_c, #0xD3           @ supervisor again
    mov r8, #0x22
    ldr r9, =0x802800
    ldr r10, =0x1000
    mov r0, #5
    swi 0x42
    str r0, [r10, #0x00]
    .word 0xE0810392            @ umull r0, r1, r2, r3: ARMv4 only, so undefined here
    str r0, [r10, #0x04]
    str r8, [r10, #0x08]
    mov r1, #0x40               @ timer A at level 5 (SCILV0 and SCILV2)
    str r1, [r9, #0xA8]
    mov r1, #0
    str r1, [r9, #0xAC]
    mov r1, #0x40
    str r1, [r9, #0xB0]
    ldr r1, =0x1F0
    str r1, [r9, #0x90]         @ TIMA
    ldr r1, [r9, #0x9C]
    orr r1, r1, #0x40
    str r1, [r9, #0x9C]         @ SCIEB: timer A too
    msr cpsr_c, #0x93           @ fast interrupts on
    mov r3, #0
    mov r4, #0
loop:                           @ an instruction done twice after a fast interrupt (a wrong return) shows at +2C
    add r3, r3, #1
    add r4, r4, #1
    cmp r3, r4
    strne r3, [r10, #0x2C]
    str r3, [r10, #0x10]
    b loop

swi_seen:
    add r0, r0, #1
    mrs r12, spsr
    str r12, [r10, #0x0C]
    movs pc, lr
undefined_seen:
    mov r0, #0x55
    movs pc, lr
    .ltorg
