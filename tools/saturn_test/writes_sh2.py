# SPDX-License-Identifier: GPL-3.0-or-later
"""Saturn programs that change a function of theirs again and again, each in another way (compare_sh2.py --writes).

  python tools/saturn_test/writes_sh2.py dma|dsp|low|own|cpu|self FILE

Compiled code may only run while memory still holds the words it was made from, so everything that writes to work RAM has
to report it (RA_CodeWrite in runtime/saturn/mednafen/ss):
  dma  the SCU's DMA copies one of two versions over the function (from video memory: it can't copy within work RAM)
  dsp  the SCU's maths chip does, with a DMA of its own
  low  the whole program lies in low work RAM (an ELF file) and the processor copies them itself
  cpu  the processor copies them itself, in high work RAM
  own  the processor's own DMA does
  self the processor changes the function it is in, some instructions ahead, while it runs
The two versions differ in one number, far enough from the function's start that only the report tells them apart. Each turn
calls the function six times and stores the sum, so one run of the wrong version changes the console's state for good.
"""
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [os.path.dirname(HERE), HERE]
import random_sh2  # noqa: E402
import scu_dsp  # noqa: E402

WAYS = ('dma', 'dsp', 'low', 'cpu', 'own', 'self')
LOW = 0x00200000
SUM, STACK = 0x0603A000, 0x06002000
SCU, VIDEO, OWN_DMA = 0x25FE0000, 0x25C10000, 0xFFFFFF80


def _words(third):
    """The function: six additions to R5, then back. 16 bytes."""
    return [0x7501, 0x7502, 0x7503, 0x7500 | third, 0x7505, 0x7506, 0x000B, 0x0009]


def program(way):
    base = LOW if way == 'low' else random_sh2.BASE
    a = random_sh2.Asm(base)
    a.branch('bra label', 'start')
    a.op('nop')
    function = a.pc                                             # (known before the maths chip's program is made)
    a.words += _words(4)
    versions = []
    for third in (4, 12):
        versions.append(a.pc)
        a.words += _words(third)
    a.label('start')
    a.const(15, STACK)
    a.const(8, versions[0] | 0x20000000)
    a.const(9, versions[1] | 0x20000000)
    a.const(12, SUM)
    a.const(1, SCU)
    a.op('mov #imm,Rn', n=5, i=0)
    if way == 'dma':                                            # both versions, one behind the other
        a.op('mov Rm,Rn', n=3, m=8)
        a.const(2, VIDEO)
        a.op('mov Rm,Rn', n=8, m=2)
        a.op('mov Rm,Rn', n=9, m=2)
        a.op('add #imm,Rn', n=9, i=16)
        a.op('mov #imm,Rn', n=4, i=8)
        a.label('copy')
        a.op('mov.l @Rm+,Rn', n=0, m=3)
        a.op('mov.l Rm,@Rn', n=2, m=0)
        a.op('add #imm,Rn', n=2, i=4)
        a.op('dt Rn', n=4)
        a.branch('bf label', 'copy')
    if way == 'dsp':
        chip = scu_dsp.assemble(f'''
            MOV #0,CT0
            MVI #{function >> 2:#x},WA0
            DMA M0,D0,#4,+4
    wait:   JMP T0,wait
            NOP
            END''')
        a.const(0, 0x8000)                                      # stopped, its program counter 0
        a.const(2, SCU + 0x80)
        a.op('mov.l Rm,@Rn', n=2, m=0)
        for word in chip:
            a.const(0, word)
            a.op('mov.l Rm,@(disp,Rn)', n=2, m=0, d=1)
    if way == 'own':
        a.const(2, OWN_DMA)
        a.const(0, 1)
        a.op('mov.l Rm,@(disp,Rn)', n=2, m=0, d=12)              # its master switch
    a.branch('bra label', 'top')
    a.op('nop')
    a.flush()

    a.label('top')                                              # the other version's turn: R8
    a.op('mov Rm,Rn', n=0, m=8)
    a.op('mov Rm,Rn', n=8, m=9)
    a.op('mov Rm,Rn', n=9, m=0)
    if way == 'dma':
        a.op('mov.l Rm,@Rn', n=1, m=8)
        for register, value in ((4, function), (8, 16), (12, 0x102), (0x14, 7), (0x10, 0x101)):
            a.const(0, value)
            a.op('mov.l Rm,@(disp,Rn)', n=1, m=0, d=register // 4)
    elif way == 'own':
        a.op('mov.l @(disp,Rm),Rn', n=0, m=2, d=3)               # (read, then 0: the old one is over)
        for register, value in ((3, 0), (0, None), (1, function | 0x20000000), (2, 4), (3, 0x5A01)):
            if value is not None:
                a.const(0, value)
            a.op('mov.l Rm,@(disp,Rn)', n=2, m=8 if value is None else 0, d=register)
    elif way == 'self':                                         # two instructions of its own, 3 and 9 ahead of the second write
        a.op('mov.w @(disp,Rm),R0', m=8, d=3)
        a.const(2, 'ahead')
        a.const(4, 0x20000000)
        a.op('or Rm,Rn', n=2, m=4)
        a.op('mov.w R0,@(disp,Rn)', n=2, d=6)
        a.op('mov.w R0,@(disp,Rn)', n=2, d=0)
        a.op('nop')
        a.op('nop')
        a.op('nop')
        a.label('ahead')
        for third in (4, 1, 1, 1, 1, 1, 4):
            a.words.append(0x7500 | third)
    else:
        a.op('mov Rm,Rn', n=3, m=8)
        if way == 'dsp':
            a.op('mov #imm,Rn', n=0, i=0)                       # into its data memory 0 from 0
            a.op('mov.l Rm,@(disp,Rn)', n=2, m=0, d=2)
        else:
            a.const(2, function | 0x20000000)
        for k in range(4):
            a.op('mov.l @Rm+,Rn', n=0, m=3)
            a.op('mov.l Rm,@(disp,Rn)', n=2, m=0, d=3 if way == 'dsp' else k)
        if way == 'dsp':
            a.const(0, 0x18000)                                 # go, from 0
            a.op('mov.l Rm,@Rn', n=2, m=0)
    a.const(4, 30 if way in ('cpu', 'self') else 300)           # until the chip is done
    a.label('wait')
    a.op('dt Rn', n=4)
    a.branch('bf label', 'wait')
    a.const(3, function)
    for _ in range(6):
        a.op('jsr @Rm', m=3)
        a.op('nop')
    a.op('mov.l Rm,@Rn', n=12, m=5)
    a.branch('bra label', 'top')
    a.op('nop')
    a.flush()
    code = a.data()
    if way != 'low':
        return code
    return (b'\x7fELF\x01\x02\x01' + bytes(9) + struct.pack('>HHIIIIIHHHHHH', 2, 42, 1, base, 52, 0, 0, 52, 32, 1, 0, 0, 0) +
            struct.pack('>8I', 1, 84, base, base, len(code), len(code), 7, 4) + code)


if __name__ == '__main__':
    if len(sys.argv) != 3 or sys.argv[1] not in WAYS:
        sys.exit(__doc__)
    with open(sys.argv[2], 'wb') as f:
        f.write(program(sys.argv[1]))
