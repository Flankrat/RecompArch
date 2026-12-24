# SPDX-License-Identifier: GPL-3.0-or-later
"""Saturn programs in which it counts when compiled code gives way, to the instruction (compare_sh2.py --give-way).

  python tools/saturn_test/give_way_sh2.py odd|dma|trap|clock FILE

In the first three it has to hand over to the interpreter before it ran anything:
  odd   a loop that jumps through a register to an odd address; its own handler for the fault goes on with the next turn.
        Done wrong, the console stands still for ever
  dma   the first processor's own DMA runs while a loop meets TAS.B right behind a load, and the second processor is busy.
        Done wrong, the console's events get a turn too many
  trap  the same with TRAPA, whose handler returns with RTE
  clock the processor starts its own DMA after a while without the bus, and looks how far it is: the bus's clock must not lag
        behind, and the DMA's cost to the processor must come at the right instruction
The first two were written by the project's hands-on review of the compiled code (PR #120).
"""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [os.path.dirname(HERE), HERE]
import random_sh2  # noqa: E402

WAYS = ('odd', 'dma', 'trap', 'clock')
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
    elif way == 'clock':
        for register, value in ((12, 0xFFFFFF80), (8, 0x25C20000), (9, 0x26048000), (10, 0x5A01), (11, 0x06048010), (13, 0xFFFFFE92)):
            a.const(register, value)
        for register, value in ((1, 0x11), (0, 1), (6, 0), (3, 0), (2, 4)):
            w('mov #imm,Rn', n=register, i=value)
        w('mov.b Rm,@Rn', n=13, m=1)                            # the cache on
        w('mov.l Rm,@(disp,Rn)', n=12, m=0, d=12)               # the DMA's master switch
        jump('top')
        a.flush()
        a.label('top')
        for k in range(4):
            w('mov.l @(disp,Rm),Rn', n=0, m=12, d=3)            # four longs from video memory
            for register, m in ((3, 3), (0, 8), (1, 9), (2, 2)):
                w('mov.l Rm,@(disp,Rn)', n=12, m=m, d=register)
            w('add #imm,Rn', n=6, i=1)                          # 1 to 32 turns without the bus
            w('mov #imm,Rn', n=0, i=31)
            w('and Rm,Rn', n=0, m=6)
            w('add #imm,Rn', n=0, i=1)
            a.label(f'idle{k}')
            w('dt Rn', n=0)
            a.branch('bf label', f'idle{k}')
            w('mov.l Rm,@(disp,Rn)', n=12, m=10, d=3)           # go
            if k & 1:
                w('mov.l @Rm,Rn', n=1, m=11)
            w('mov #imm,Rn', n=5, i=12)
            a.label(f'on{k}')
            w('dt Rn', n=5)
            a.branch('bf label', f'on{k}')
            for register in (1, 2):                             # how far is it?
                w('mov.l @(disp,Rm),Rn', n=7, m=12, d=register)
                w('add Rm,Rn', n=4, m=7)
            w('mov.l Rm,@Rn', n=11, m=4)
            a.label(f'end{k}')
            w('mov.l @(disp,Rm),Rn', n=0, m=12, d=3)
            w('tst #imm,R0', i=2)
            a.branch('bt label', f'end{k}')
        jump('top')
        a.flush()
        a.label('trap')
        w('rte')
        w('nop')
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
