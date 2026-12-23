# SPDX-License-Identifier: GPL-3.0-or-later
"""Saturn programs in which compiled code has to hand over to the interpreter before it ran anything (compare_sh2.py --give-way).

  python tools/saturn_test/give_way_sh2.py odd|dma|trap FILE

  odd   a loop that jumps through a register to an odd address; its own handler for the fault goes on with the next turn.
        Done wrong, the console stands still for ever
  dma   the first processor's own DMA runs while a loop meets TAS.B right behind a load, and the second processor is busy.
        Done wrong, the console's events get a turn too many
  trap  the same with TRAPA, whose handler returns with RTE
First written by the project's hands-on review of the compiled code (PR #120).
"""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [os.path.dirname(HERE), HERE]
import random_sh2  # noqa: E402

WAYS = ('odd', 'dma', 'trap')
STACK = 0x06003E00


def program(way):
    a = random_sh2.Asm(random_sh2.BASE)
    w = a.op

    def jump(label):
        a.branch('bra label', label)
        w('nop')

    def store(address, value, size='l'):
        a.const(1, address)
        a.const(0, value)
        w(f'mov.{size} Rm,@Rn', n=1, m=0)

    a.const(15, STACK)
    a.const(0, 'vectors')
    w('ldc Rn,VBR', n=0)
    w('mov #imm,Rn', n=5, i=0)
    if way == 'odd':
        a.const(3, 0x06005001)
        jump('top')
        a.flush()
        a.label('top')
        w('jmp @Rm', m=3)
        w('nop')
        a.label('trap')                                         # the fault's handler: counts, and never returns
        w('add #imm,Rn', n=5, i=1)
        a.const(15, STACK)
        jump('top')
        a.flush()
    else:
        a.const(9, 0x26048000)
        a.const(8, 0xFFFFFF80)                                  # the processor's own DMA
        a.const(7, 0x0604A000)
        store(0x26000250, 'second')                             # the second processor on
        store(0x20100063, 1, 'b')
        store(0x2010001F, 2, 'b')
        store(0xFFFFFFB0, 1)
        jump('top')
        a.flush()
        a.label('top')                                          # 512 longs from video memory
        w('mov.l @(disp,Rm),Rn', n=0, m=8, d=3)
        for register, value in ((3, 0), (0, 0x25C20000), (1, 0x26060000), (2, 512), (3, 0x5A01)):
            a.const(0, value)
            w('mov.l Rm,@(disp,Rn)', n=8, m=0, d=register)
        w('mov #imm,Rn', n=6, i=90)
        a.label('loop')
        w('add #imm,Rn', n=5, i=1)
        for k in range(5):
            if way == 'dma':
                w('tas.b @Rn', n=9)
            else:
                w('trapa #imm', i=0x40)
            if k < 4:
                a.branch('bt label', f'on{k}')                  # (a place compiled code can be entered)
                a.label(f'on{k}')
                w('mov.l @Rm,Rn', n=0, m=7)
        w('mov.l Rm,@Rn', n=7, m=5)
        w('mov.l @Rm,Rn', n=4, m=9)
        w('dt Rn', n=6)
        a.branch('bf label', 'loop')
        jump('top')
        a.flush()
        a.label('second')
        a.const(1, 0x26070000)
        a.label('more')
        w('add #imm,Rn', n=2, i=1)
        w('mov.l Rm,@Rn', n=1, m=2)
        a.branch('bra label', 'more')
        w('add #imm,Rn', n=4, i=1)
        a.flush()
        a.label('trap')
        w('rte')
        w('nop')
    if len(a.words) % 2:
        w('nop')
    a.label('vectors')
    for _ in range(128):
        a.fixes.append((len(a.words), None, 'trap'))
        a.words += [0, 0]
    return a.data()


if __name__ == '__main__':
    if len(sys.argv) != 3 or sys.argv[1] not in WAYS:
        sys.exit(__doc__)
    with open(sys.argv[2], 'wb') as f:
        f.write(program(sys.argv[1]))
