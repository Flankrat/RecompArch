@ SPDX-License-Identifier: GPL-3.0-or-later
@ What compilers expect beside arm_far.c. Written for the test from what the calls must do:
@   __gnu_thumb1_case_*: called with a number in r0 and a table right behind the call; goes to the call's return address
@   plus twice the entry (uqi, sqi: bytes; uhi, shi: halfwords), or plus the entry (si: words, the table aligned to 4).
@   Everything but LR and the flags stays as it was (r12 is free, and si may change r0).
    .syntax unified
    .text
    .thumb
    .macro helper name, load, wide
    .global \name
    .thumb_func
\name:
    push {r1, r2}
    mov r1, lr
    lsrs r1, r1, #1
    lsls r1, r1, #1
    .if \wide
    lsls r2, r0, #1
    \load r2, [r1, r2]
    .else
    \load r2, [r1, r0]
    .endif
    lsls r2, r2, #1
    add lr, r2
    pop {r1, r2}
    bx lr
    .endm
    helper __gnu_thumb1_case_uqi, ldrb, 0
    helper __gnu_thumb1_case_sqi, ldrsb, 0
    helper __gnu_thumb1_case_uhi, ldrh, 1
    helper __gnu_thumb1_case_shi, ldrsh, 1

    .global __gnu_thumb1_case_si
    .thumb_func
__gnu_thumb1_case_si:
    push {r1}
    mov r1, lr
    adds r1, r1, #1         @ (LR has bit 0 set)
    lsrs r1, r1, #2
    lsls r1, r1, #2
    lsls r0, r0, #2
    ldr r0, [r1, r0]
    adds r0, r0, r1
    mov lr, r0
    pop {r1}
    mov pc, lr

    @ r0 / r1 -> r0, what is left -> [r2]: one bit after the other
    .global divide
    .thumb_func
divide:
    push {r4, r5, lr}
    movs r3, #0
    movs r4, #32
1:  lsls r0, r0, #1
    adcs r3, r3
    cmp r3, r1
    blo 2f
    subs r3, r3, r1
    adds r0, r0, #1
2:  subs r4, r4, #1
    bne 1b
    str r3, [r2]
    pop {r4, r5}
    pop {r3}
    bx r3

    .global __aeabi_uidivmod
    .thumb_func
__aeabi_uidivmod:
    push {r2, lr}
    mov r2, sp
    bl divide
    ldr r1, [sp]
    pop {r2, r3}
    bx r3
