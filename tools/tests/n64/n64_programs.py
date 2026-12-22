# SPDX-License-Identifier: GPL-3.0-or-later
"""The tests' own Nintendo 64 programs, written for them (no game code)."""
import n64_asm as asm

ENTRY = 0x80001000
OVERLAY = 0x80200000        # where both overlays run
OV_A, OV_B = 0x8000, 0x9000  # where they are in the file

MAIN = '''
start:
    la    t0, vector            # copy the exception handler to 80000180 and tell the instruction cache
    li    t1, 0x80000180
    addiu t2, zero, 14
copy_vec:
    lw    t3, 0(t0)
    sw    t3, 0(t1)
    addiu t0, t0, 4
    addiu t2, t2, -1
    bne   t2, zero, copy_vec
    addiu t1, t1, 4
    li    t1, 0x80000180
    cache 0x10, 0(t1)
    la    s7, results
    jal   sums
    addiu a0, zero, 100
    sd    v0, 0(s7)
    addiu s0, zero, 0           # a switch with six cases, called for 0..7
again:
    jal   pick
    move  a0, s0
    addu  s1, s1, v0
    addiu s0, s0, 1
    slti  at, s0, 8
    bnel  at, zero, again
    dsll  s1, s1, 1             # only when taken
    sd    s1, 8(s7)
    jal   floats
    nop
    # the two overlays, one after the other at the same address, twice
    addiu s2, zero, 0
turns:
    la    t0, 0xB0008000        # A
    andi  t1, s2, 1
    sll   t1, t1, 12            # or B, 0x1000 further on
    jal   load_overlay
    addu  a0, t0, t1
    la    t9, 0x80200000
    jalr  ra, t9
    addiu a0, s2, 5
    dsll  s3, s3, 8
    daddu s3, s3, v0
    addiu s2, s2, 1
    slti  at, s2, 4
    bne   at, zero, turns
    nop
    sd    s3, 40(s7)
    # exceptions: a system call, a missing page (in a delay slot too), an overflow
    syscall
    lw    t5, 0x40(zero)
    beq   zero, zero, over
    lw    t6, 0x44(zero)
    addiu s4, zero, 99          # never
over:
    li    t0, 0x7FFFFFFF
    addi  t7, t0, 1
    sd    s6, 48(s7)            # how many exceptions
    sd    s5, 56(s7)            # their codes
    # a program that changes its own code
    la    t0, patched
    li    t1, 0x24020007        # addiu v0, zero, 7
    jal   patched
    nop
    move  s0, v0
    sw    t1, 0(t0)             # without telling the instruction cache
    jal   patched
    nop
    dsll  s0, s0, 4
    or    s0, s0, v0
    addiu t1, t1, 2             # again, and telling it
    sw    t1, 0(t0)
    cache 0x10, 0(t0)
    jal   patched
    nop
    dsll  s0, s0, 4
    or    s0, s0, v0
    sd    s0, 64(s7)
    li    t0, 0xBFFFFFF0
    sw    zero, 0(t0)
forever:
    b     forever
    nop

patched:
    addiu v0, zero, 3
    jr    ra
    nop

sums:                           # 1 + 2 + ... + a0
    addiu v0, zero, 0
sums_more:
    addu  v0, v0, a0
    addiu a0, a0, -1
    bgtz  a0, sums_more
    nop
    jr    ra
    nop

pick:
    sltiu at, a0, 6
    beq   at, zero, pick_other
    sll   t0, a0, 2
    lui   at, %hi(table)
    addu  at, at, t0
    lw    t0, %lo(table)(at)
    jr    t0
    nop
case0:
    jr    ra
    addiu v0, zero, 11
case1:
    jr    ra
    addiu v0, zero, 22
case2:
    mult  a0, a0
    mflo  v0
    jr    ra
    addiu v0, v0, 1000
case3:
    b     case0
    nop
case4:
    ddiv  a0, a0
    mflo  v0
    jr    ra
    nop
pick_other:
    jr    ra
    addiu v0, zero, -1

floats:
    lui   t0, 0x3FC0            # 1.5
    mtc1  t0, $f4
    lui   t0, 0x4010            # 2.25
    mtc1  t0, $f6
    add.s $f8, $f4, $f6
    mul.s $f10, $f8, $f6
    div.s $f12, $f10, $f4
    cvt.d.s $f14, $f12
    sqrt.d $f16, $f14
    swc1  $f8, 16(s7)
    swc1  $f12, 20(s7)
    sdc1  $f16, 24(s7)
    c.lt.s $f4, $f6
    bc1t  float_less
    addiu v0, zero, 1
    addiu v0, zero, 2
float_less:
    trunc.w.d $f18, $f16
    mfc1  t0, $f18
    sw    t0, 32(s7)
    jr    ra
    sw    v0, 36(s7)

load_overlay:                   # 0x100 bytes from the cartridge at a0 to 80200000
    la    t2, 0x80200000
    addiu t3, zero, 0x100
load_more:
    lw    t4, 0(a0)
    addiu a0, a0, 4
    sw    t4, 0(t2)
    addiu t3, t3, -4
    bne   t3, zero, load_more
    addiu t2, t2, 4
    la    t2, 0x80200000
    addiu t3, zero, 8
load_clear:
    cache 0x10, 0(t2)
    addiu t3, t3, -1
    bne   t3, zero, load_clear
    addiu t2, t2, 32
    jr    ra
    nop

vector:                         # counts, notes the code, goes on after the instruction (or its branch: not needed twice)
    mfc0  k0, 13
    andi  k1, k0, 0x7C
    dsll  s5, s5, 8
    or    s5, s5, k1
    addiu s6, s6, 1
    mfc0  k1, 14
    bgez  k0, vector_plain      # in a delay slot?
    addiu k1, k1, 4
    addiu k1, k1, 8             # past the branch, its slot and the line it jumps over
vector_plain:
    b     vector_rest
    nop
    .word 0
vector_rest:
    mtc0  k1, 14
    eret
table:
    .word case0
    .word case1
    .word case2
    .word case3
    .word case4
    .word case1
results:
    .space 80
'''

OVERLAY_A = '''
ov:
    addiu sp, sp, -16
    sd    ra, 0(sp)
    jal   ov_square
    nop
    jal   ov_plus
    move  a0, v0
    jal   ov_plus
    move  a0, v0
    jal   ov_last
    move  a0, v0
    ld    ra, 0(sp)
    jr    ra
    addiu sp, sp, 16
ov_square:
    multu a0, a0
    mflo  v0
    jr    ra
    nop
ov_plus:
    jr    ra
    addiu v0, a0, 1
ov_last:
    jr    ra
    andi  v0, a0, 0xFF
'''

OVERLAY_B = '''
ov:
    addiu sp, sp, -16
    sd    ra, 0(sp)
    jal   ov_double
    addiu a0, a0, 3
    jal   ov_minus
    move  a0, v0
    jal   ov_odd
    move  a0, v0
    ld    ra, 0(sp)
    jr    ra
    addiu sp, sp, 16
ov_minus:
    addiu v0, a0, -1
    bltzl v0, ov_minus_out
    addiu v0, zero, 0
    nop
ov_minus_out:
    jr    ra
    nop
ov_double:
    jr    ra
    sll   v0, a0, 1
ov_odd:
    jr    ra
    ori   v0, a0, 1
'''


def main_program(entry=ENTRY, header_entry=None):
    """(cartridge bytes, labels of the main part)."""
    source = MAIN
    # the vector is reached by copying, so its branch is relative and it may run anywhere
    code, labels = asm.assemble(source, entry)
    a, _ = asm.assemble(OVERLAY_A, OVERLAY)
    b, _ = asm.assemble(OVERLAY_B, OVERLAY)
    return asm.cartridge([(0x1000, code), (OV_A, a), (OV_B, b)], header_entry or entry, size=0xA000), labels
