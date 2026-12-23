@ SPDX-License-Identifier: GPL-3.0-or-later
@ For test_arm_functions.py: what older compilers and hand-written code do that today's compilers
@ don't. Switches of armcc's kind, calls spelled MOV LR, PC, a function that runs on into the next one,
@ flags as a result, a jump out of nested calls (longjmp), a stack of one's own. run(which, x).
    .syntax unified
    .text
    .global run
    .type run, %function
    .arm
run:
    push {r4-r11, lr}
    mov r4, r0
    mov r0, r1
    cmp r4, #12
    addls pc, pc, r4, lsl #2          @ a table of branches
    b .Lnone
    b .Lt0
    b .Lt1
    b .Lt2
    b .Lt3
    b .Lt4
    b .Lt5
    b .Lt6
    b .Lt7
    b .Lt8
    b .Lt9
    b .Lt10
    b .Lt11
    b .Lt12
.Lnone:
    mvn r0, #0
.Lout:
    pop {r4-r11, pc}

.Lt0:                                 @ a table of addresses
    and r1, r0, #7
    cmp r1, #4
    ldrls pc, [pc, r1, lsl #2]
    b .Lout
    .word .L0a, .L0b, .L0c, .L0b, .L0a
.L0a: add r0, r0, #100
    b .Lout
.L0b: add r0, r0, #200
.L0c: add r0, r0, #300
    b .Lout
.Lt1:                                 @ a call without BLX, twice
    ldr r3, =double_it
    mov lr, pc
    bx r3
    adr r2, pointers
    mov lr, pc
    ldr pc, [r2, #4]
    b .Lout
.Lt2: blx thumb_switch
    b .Lout
.Lt3: bl runs_on
    b .Lout
.Lt4:                                 @ flags as a result
    bl compare
    movhi r0, #1
    movls r0, #2
    adc r0, r0, r0
    b .Lout
.Lt5:                                 @ longjmp out of three calls
    ldr r5, =buffer
    str sp, [r5]
    adr r1, .L5back
    str r1, [r5, #4]
    bl deep
    mov r0, #0
.L5back:
    add r0, r0, #7
    b .Lout
.Lt6:                                 @ a stack of its own
    ldr r1, =other_stack + 256
    mov r2, sp
    mov sp, r1
    push {r2, lr}
    bl double_it
    pop {r2, lr}
    mov sp, r2
    b .Lout
.Lt7:                                 @ flags kept over a call that doesn't touch them
    cmp r0, #20
    bl leaves_flags
    addgt r0, r0, #1000
    sublt r0, r0, #1000
    b .Lout
.Lt8:                                 @ an atomic add
    ldr r1, =buffer
    mov r3, #0
    str r3, [r1]
.L8a: ldrex r2, [r1]
    add r2, r2, r0
    strex r3, r2, [r1]
    cmp r3, #0
    bne .L8a
    ldr r0, [r1]
    subs r0, r0, #1
    bne .L8b
.L8b: b .Lout
.Lt9:                                 @ returns through another register than LR
    bl back_by_r12
    b .Lout
.Lt10:                                @ a tail call by a register, into Thumb
    bl by_register
    b .Lout
.Lt11:                                @ registers handed over a call as no calling standard allows
    mov r12, r0
    mov r6, #3
    bl odd_registers
    add r0, r12, r6
    b .Lout
.Lt12:                                @ the caller's flags, read by the function called
    cmp r0, #9
    bl reads_flags
    b .Lout
    .ltorg
pointers: .word 0, double_it

double_it: add r0, r0, r0
    bx lr
leaves_flags: add r0, r0, #1
    bx lr
compare: cmp r0, #10
    bx lr
reads_flags: moveq r0, #1
    movne r0, #0
    adc r0, r0, #0
    bx lr
odd_registers: add r12, r12, #5
    mul r6, r12, r6
    bx lr
back_by_r12:
    push {lr}
    add r0, r0, #11
    pop {r12}
    bx r12
runs_on: add r0, r0, #1               @ (no return: goes on into the function behind it)
alone: add r0, r0, #10
    bx lr
.global keep_alone
keep_alone:
    push {lr}
    bl alone
    pop {pc}
by_register:
    ldr r3, =thumb_double
    bx r3
deep: push {r4, lr}
    bl deeper
    pop {r4, pc}
deeper: push {r4, r5, lr}
    cmp r0, #5
    bne 1f
    bl jump_out
1:  add r0, r0, #50
    pop {r4, r5, pc}
jump_out:
    ldr r2, =buffer
    ldr sp, [r2]
    add r0, r0, #1
    ldr pc, [r2, #4]
    .ltorg

    .thumb
    .type thumb_double, %function
    .thumb_func
thumb_double: adds r0, r0, r0
    adds r0, #1
    bx lr
    .balign 4
    .type thumb_switch, %function
    .thumb_func
thumb_switch:                         @ a table behind the call of a helper
    push {r4, lr}
    movs r3, #7
    ands r3, r0
    bl switch8
.Ltable:
    .byte 5, (.Lsa - .Ltable) / 2, (.Lsb - .Ltable) / 2, (.Lsc - .Ltable) / 2, (.Lsa - .Ltable) / 2, (.Lsc - .Ltable) / 2, (.Lsd - .Ltable) / 2, 0
.Lsa: adds r0, #1
    b .Lse
.Lsb: adds r0, #2
    b .Lse
.Lsc: adds r0, #3
.Lsd: adds r0, #4
.Lse: pop {r4, pc}
    .type switch8, %function
    .thumb_func
switch8:                              @ r3: which. LR (+ 1 for Thumb): a byte with their number, then their distances
    bx pc
    nop
    .arm
    ldrb r12, [lr, #-1]
    cmp r3, r12
    ldrblo r3, [lr, r3]
    ldrbhs r3, [lr, r12]
    add r12, lr, r3, lsl #1
    bx r12

    .bss
buffer: .space 16
    .balign 8
other_stack: .space 256
