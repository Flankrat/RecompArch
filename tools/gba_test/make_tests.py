#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes the programs recomparch_gba_test compares: small cartridges of our own, full of random ARM
and Thumb instructions in every form a program can use, and their recompiled code.

What is in them: arithmetic with all shifts, multiplications, loads and stores of every kind to every
memory (also odd addresses, the cartridge, registers that can't be read, places where nothing
is), blocks of registers, jumps, calls and returns between ARM and Thumb in all the usual ways,
switch tables, calls through computed addresses that can't be seen ahead, system calls, changes of
the processor's mode, waiting times that change, DMA, code copied to RAM, and timers and picture lines
that interrupt all of it at any moment. No game code and no console code: everything is written out
below. The header's picture area is left empty.

Usage: make_tests.py --out <folder> [--seeds N] [--first-seed N] [--cells N] [--also <folder with .gba files>]
--also: other free test programs, compared too (CMake: RECOMP_GBA_TEST_ROMS)
<folder>/missed/<name>.txt, if there: code the comparison's --missed found, compiled as well
Output: <folder>/roms/*.gba, <folder>/code/*.c (two versions of each program's code, see gba_test.h)
"""
import argparse
import glob
import os
import random
import re
import struct
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
from gameboy import gba_recomp  # noqa: E402

ROM = 0x08000000
AL, EQ, NE = 14, 0, 1
IWRAM, EWRAM, IO, PALETTE, VRAM, OAM, SRAM = 0x03000000, 0x02000000, 0x04000000, 0x05000000, 0x06000000, 0x07000000, 0x0E000000
WORK = 0x03001000       # where the programs' own data goes in fast RAM (4 KB; the stacks are far above)
RAM_CODE = 0x03003000
SP, LR, PC = 13, 14, 15
PTR, KEEP, TMP = 10, 11, 12     # ARM cells: an address made just before its use, the round's number, a scratch register


class Asm:
    """Code at a fixed address, with labels, constants placed behind it, and both instruction sets"""

    def __init__(self, base):
        self.base, self.out = base, bytearray()
        self.labels, self.fixes, self.pool = {}, [], []

    @property
    def here(self):
        return self.base + len(self.out)

    def label(self, name):
        self.labels[name] = self.here

    def w(self, word):
        self.out += struct.pack('<I', word & 0xFFFFFFFF)

    def h(self, half):
        self.out += struct.pack('<H', half & 0xFFFF)

    def align(self):
        while len(self.out) & 3:
            self.h(0x46C0)

    # ---- ARM ----
    def b(self, name, cond=AL, link=False):
        self.fixes.append((len(self.out), 'b', name))
        self.w(cond << 28 | 0x0A000000 | link << 24)

    def constant(self, rd, value, cond=AL):
        """ldr rd, =value (or a label's address; ('t', label): with bit 0 set)"""
        self.pool.append((len(self.out), 'arm', value))
        self.w(cond << 28 | 0x059F0000 | rd << 12)

    # ---- Thumb ----
    def tb(self, name):
        self.fixes.append((len(self.out), 'tb', name))
        self.h(0xE000)

    def tbc(self, name, cond):
        self.fixes.append((len(self.out), 'tbc', name))
        self.h(0xD000 | cond << 8)

    def tbl(self, name):
        self.fixes.append((len(self.out), 'tbl', name))
        self.h(0xF000)
        self.h(0xF800)

    def tconstant(self, rd, value):
        self.pool.append((len(self.out), 'thumb', value))
        self.h(0x4800 | rd << 8)

    def flush(self):
        """The constants asked for so far; nothing may run on into them"""
        self.align()
        for at, kind, value in self.pool:
            here = len(self.out)
            if kind == 'arm':
                word = struct.unpack_from('<I', self.out, at)[0]
                struct.pack_into('<I', self.out, at, word | here - at - 8)
            else:
                half = struct.unpack_from('<H', self.out, at)[0]
                struct.pack_into('<H', self.out, at, half | (here - (at + 4 & ~3)) // 4)
            if not isinstance(value, int):
                self.fixes.append((here, 'word', value))
                value = 0
            self.w(value)
        self.pool = []

    def finish(self):
        self.flush()
        for at, kind, name in self.fixes:
            odd = isinstance(name, tuple)
            to = self.labels[name[1] if odd else name] | int(odd)
            away = to - (self.base + at) - (8 if kind == 'b' else 4)
            if kind == 'word':
                struct.pack_into('<I', self.out, at, to)
            elif kind == 'b':
                word = struct.unpack_from('<I', self.out, at)[0]
                struct.pack_into('<I', self.out, at, word | away >> 2 & 0xFFFFFF)
            elif kind == 'tb':
                assert -2048 <= away < 2048
                struct.pack_into('<H', self.out, at, 0xE000 | away >> 1 & 0x7FF)
            elif kind == 'tbc':
                assert -256 <= away < 256
                half = struct.unpack_from('<H', self.out, at)[0]
                struct.pack_into('<H', self.out, at, half | away >> 1 & 0xFF)
            else:
                struct.pack_into('<HH', self.out, at, 0xF000 | away >> 12 & 0x7FF, 0xF800 | away >> 1 & 0x7FF)
        return bytes(self.out)


class Maker:
    def __init__(self, seed, cells):
        self.r, self.a, self.cells = random.Random(seed), Asm(ROM), cells
        self.n = 0
        self.leaves = []        # (label, thumb): functions to call
        self.parts = set()      # labels where a stretch of ARM (a...) or Thumb (t...) begins

    def new(self, what='l'):
        self.n += 1
        return f'{what}{self.n}'

    def reg(self):
        return self.r.randrange(10)

    def address(self, size):
        """Somewhere in memory where a test may read and write -> address"""
        r = self.r
        region, room = r.choice(((IWRAM, 0), (IWRAM, 0), (EWRAM, 0x3F000), (PALETTE, 0x300), (VRAM, 0x17000), (OAM, 0x300), (SRAM, 0x7000)))
        at = WORK + r.randrange(0x100, 0xE00) if region == IWRAM else region + r.randrange(0x100, room)
        return at if r.random() < 0.15 else at & -size

    def odd_place(self):
        """Somewhere only to read: the ROM, past its end, registers, the system's memory, nowhere"""
        r = self.r
        return r.choice((ROM + r.randrange(0x1000), ROM + 0x01000000 + r.randrange(0x1000), IO + 2 * r.randrange(0x30), IO + 0x100 + 2 * r.randrange(8),
                         IO + 0x130, IO + 0x200 + 2 * r.randrange(5), r.randrange(0x4000), 0x10000000 + r.randrange(0x1000),
                         0x0A000000 + r.randrange(0x1000), 0x00004000 + r.randrange(0x1000)))

    # ------------------------------------------------------------------------------------ ARM cells
    def cond(self):
        return self.r.choice((AL,) * 6 + tuple(range(14)))

    def arm_data(self):
        r = self.r
        op, s = r.randrange(16), r.randrange(2)
        if 8 <= op < 12:
            s = 1
        rn = 0 if op in (13, 15) else r.choice((self.reg(), self.reg(), TMP, KEEP, SP, PC))
        rd = 0 if 8 <= op < 12 else r.choice((self.reg(), self.reg(), TMP))
        word = self.cond() << 28 | op << 21 | s << 20 | rn << 16 | rd << 12
        kind = r.randrange(3)
        rm = r.choice((self.reg(), self.reg(), self.reg(), TMP, PC))
        if kind == 0:
            word |= 1 << 25 | r.randrange(4096)
        elif kind == 1:
            word |= r.randrange(32) << 7 | r.randrange(4) << 5 | rm
        else:
            if r.random() < 0.5:                                        # amounts around 32 are the interesting ones
                self.a.w(0xE3A00000 | TMP << 12 | r.choice((0, 1, 31, 32, 33, 64, 255)))
                word |= TMP << 8
            else:
                word |= self.reg() << 8
            word |= 1 << 4 | r.randrange(4) << 5 | rm
        self.a.w(word)

    def factor(self):
        """A second factor at the edge of where the multiplier needs one step more"""
        return (1 << 8 * self.r.randrange(1, 4)) + self.r.choice((0, 0, -1, 1)) ^ self.r.choice((0, 0xFFFFFFFF))

    def arm_multiply(self):
        r = self.r
        rd, rm, rs, rn = r.sample(range(10), 4)
        way = r.random()
        if way < 0.3:
            self.a.constant(rs, self.factor())
        elif way < 0.6:                                                 # (few bytes in the factor: less time)
            self.a.w(0xE1A00000 | rs << 12 | r.randrange(1, 32) << 7 | r.choice((1, 2)) << 5 | rs)
        kind = r.choice((0, 1, 4, 5, 6, 7))
        self.a.w(self.cond() << 28 | kind << 21 | r.randrange(2) << 20 | rd << 16 | (rn if kind else 0) << 12 | rs << 8 | 0x90 | rm)

    def arm_memory(self):
        r, a = self.r, self.a
        kind = r.choice(('word', 'word', 'byte', 'half', 'signed byte', 'signed half', 'swap'))
        size = {'word': 4, 'byte': 1, 'signed byte': 1, 'swap': 4}.get(kind, 2)
        store = kind in ('word', 'byte', 'half') and r.random() < 0.5
        where = self.address(size) if store or kind == 'swap' or r.random() < 0.6 else self.odd_place()
        a.constant(PTR, where)
        rd = r.choice((self.reg(), self.reg(), self.reg(), TMP, PC if store and kind == 'word' else self.reg()))
        cond = self.cond()
        if kind == 'swap':
            byte = r.randrange(2)
            a.w(cond << 28 | 0x01000090 | byte << 22 | PTR << 16 | self.reg() << 12 | self.reg())
            return
        by_register = r.random() < 0.4
        if by_register:
            a.w(0xE2000000 | self.reg() << 16 | TMP << 12 | r.choice((0x0C, 0x3F, 0x7C)))
            if rd == TMP:
                rd = 0
        p, u = r.randrange(2), r.randrange(2)
        w = r.randrange(2) if p else 0
        top = cond << 28 | p << 24 | u << 23 | w << 21 | (not store) << 20 | PTR << 16 | rd << 12
        if kind in ('word', 'byte'):
            offset = 1 << 25 | r.choice((0, 0, 1, 2)) << 7 | r.randrange(4) << 5 | TMP if by_register else r.randrange(0x40)
            if by_register and offset >> 5 & 3 and not offset >> 7 & 31:
                offset |= 2 << 7                                        # (by 0 means by 32 there: too far away)
            if by_register and offset >> 5 & 3 == 3:
                offset ^= 3 << 5                                        # (turned to the right: far away as well)
            a.w(top | 1 << 26 | (kind == 'byte') << 22 | offset)
        else:
            code = {'half': 1, 'signed byte': 2, 'signed half': 3}[kind]
            offset = TMP if by_register else 1 << 22 | r.randrange(4) << 8 | r.randrange(16)
            a.w(top | 0x90 | code << 5 | offset)

    def arm_block(self):
        r, a = self.r, self.a
        load, base = r.randrange(2), PTR
        if load and r.random() < 0.15:      # its first word lies where the base doesn't point: nowhere, or among the registers
            a.constant(PTR, r.choice((EWRAM, IO, PALETTE, 0x03FFFFFC, 0x04FFFFFC)))
        else:
            a.constant(PTR, self.address(4) if r.random() < 0.8 or not load else self.odd_place() & ~3)
        regs = 0
        while not regs:
            regs = r.randrange(1 << 10) | r.randrange(2) << TMP | r.randrange(2) << LR
        if not load and r.random() < 0.2:
            regs |= 1 << PC
        if r.random() < 0.15:
            regs |= 1 << PTR
        a.w(self.cond() << 28 | 0x08000000 | r.randrange(4) << 23 | r.randrange(2) << 21 | load << 20 | base << 16 | regs)

    def arm_skip(self):
        name = self.new()
        self.a.b(name, self.r.randrange(14))
        for _ in range(self.r.randrange(1, 5)):
            self.arm_data()
        self.a.label(name)

    def arm_never(self):
        """Condition 15: no instruction, whatever the rest says"""
        self.arm_data()
        self.a.out[-1] |= 0xF0
        name = self.new('a')            # (the finder stops there)
        self.a.label(name)
        self.parts.add(name)

    def arm_call(self):
        r, a = self.r, self.a
        label, thumb = r.choice(self.leaves)
        way = r.randrange(4)
        if way == 0 and not thumb:
            a.b(label, self.cond(), link=True)
        elif way == 1:                                                  # mov lr, pc; bx r: an address nobody sees ahead
            hidden = r.randrange(1, 1 << 20)
            a.constant(TMP, ('t', label) if thumb else label)
            a.w(0xE2800000 | TMP << 16 | PTR << 12 | hidden & 0xFF)
            a.w(0xE2400000 | PTR << 16 | TMP << 12 | hidden & 0xFF)
            a.w(0xE1A0E00F)
            a.w(0xE12FFF10 | TMP)
        else:
            a.constant(TMP, ('t', label) if thumb else label)
            a.w(0xE1A0E00F)
            a.w(0xE12FFF10 | TMP if thumb or way == 2 else 0xE1A0F000 | TMP)

    def arm_switch(self):
        r, a = self.r, self.a
        done, cases = self.new(), [self.new('c') for _ in range(4)]
        a.w(0xE2000003 | self.reg() << 16 | TMP << 12)
        if r.random() < 0.5:
            a.w(0xE3500000 | TMP << 16 | 3)                             # cmp; ldrls pc, [pc, r, lsl #2]
            a.w(0x979FF100 | TMP)
            a.b(done)
            for c in cases:
                a.fixes.append((len(a.out), 'word', c))
                a.w(0)
        else:
            a.w(0xE3500000 | TMP << 16 | 3)                             # cmp; addls pc, pc, r, lsl #2
            a.w(0x908FF100 | TMP)
            a.b(done)
            for c in cases:
                a.b(c)
        for c in cases:
            a.label(c)
            self.arm_data()
            a.b(done)
        a.label(done)

    def arm_status(self):
        r, a = self.r, self.a
        kind = r.randrange(5)
        if kind == 0:
            a.w(0xE10F0000 | self.reg() << 12)                          # mrs r, cpsr
        elif kind == 1:
            a.w(0xE128F000 | self.reg())                                # msr cpsr_f, r
        elif kind == 2:
            a.w(0xE328F20F | r.randrange(16) << 0 & 0xF)                # msr cpsr_f, #n << 28
        elif kind == 3:                                                 # to Thumb without a jump: what was read ahead runs, not this
            a.w(0xE321F03F)
            a.w(0xE1A00000)
            name = self.new('t')
            a.label(name)                                               # (runs a nop here and add r0, #1 a place later)
            self.parts.add(name)
            a.h(0x3001)
            a.h(0x46C0)
            a.h(0x4778)                                                 # bx pc
            a.h(0x46C0)
        else:                                                           # into interrupt or system mode and back
            a.w(0xE321F000 | r.choice((0x92, 0x93, 0x9F, 0x12)))
            a.w(0xE14F0000 | self.reg() << 12)                          # mrs r, spsr
            self.arm_data()
            a.w(0xE321F01F)

    def arm_user(self):
        """From interrupt mode: the user's own SP and LR into memory and back (LDM and STM with ^), LDRT and STRT"""
        r, a = self.r, self.a
        a.constant(PTR, r.choice((WORK, EWRAM)) + 4 * r.randrange(0x40, 0x300))
        a.w(0xE321F092)                                                 # msr cpsr_c, #92
        regs = 0x6000 | r.randrange(1 << 10)
        for word in (0xE8C00000 | PTR << 16 | regs, 0xE8D00000 | PTR << 16 | regs,
                     0xE4A00000 | PTR << 16 | self.reg() << 12 | r.randrange(16) * 4, 0xE4B00000 | PTR << 16 | self.reg() << 12 | r.randrange(16) * 4):
            name = self.new('a')                                        # (the finder stops there)
            a.label(name)
            self.parts.add(name)
            a.w(word)
        name = self.new('a')
        a.label(name)
        self.parts.add(name)
        a.w(0xE1A0000D | self.reg() << 12)                              # mov r, sp: the interrupts'
        a.w(0xE321F01F)

    def arm_system(self):
        r, a = self.r, self.a
        call = r.choice((0x06, 0x06, 0x07, 0x08, 0x08, 0x0A, 0x0A, 0x0B, 0x0B, 0x0C, 0x0C, 0x04, 0x02))
        self.system_registers(call)
        a.w(self.r.choice((AL, AL, 0, 1)) << 28 | 0x0F000000 | call << 16)

    def system_registers(self, call):
        a, r = self.a, self.r
        if call in (6, 7):
            a.w(0xE3800001 | 1 << 16 | 1 << 12)                         # (never divide by 0)
            a.w(0xE3800001)
        elif call in (0x0B, 0x0C):
            a.constant(0, ROM + 32 * r.randrange(64))
            a.constant(1, EWRAM + 0x1000 + 32 * r.randrange(64))
            a.w(0xE3A02000 | 8 * r.randrange(1, 5))
        elif call == 0x04:
            a.w(0xE3A00000 | r.randrange(2))
            a.w(0xE3A01008 | r.choice((0, 2)))                          # timer 0's interrupt, or a picture line's
        # (0x05 waits for the next picture, 0x02 for any interrupt)

    def arm_waits(self):
        """Other waiting times for the cartridge, with and without reading ahead"""
        a, r = self.a, self.r
        a.constant(PTR, IO + 0x204)
        a.constant(TMP, r.choice((0x0000, 0x4317, 0x4014, 0x4000, 0x0018, 0x46D6, r.randrange(0x8000) & 0x47FF)))
        a.w(0xE1C000B0 | PTR << 16 | TMP << 12)

    def arm_dma(self):
        a, r = self.a, self.r
        a.constant(PTR, IO + 0xD4)
        a.constant(0, r.choice((ROM, WORK, EWRAM)) + 4 * r.randrange(64))
        a.constant(1, EWRAM + 0x2000 + 4 * r.randrange(64))
        a.constant(2, (0x84000000 if r.randrange(2) else 0x80000000) + r.randrange(1, 40))
        a.w(0xE8800007 | PTR << 16)                                     # stm r10, {r0-r2}

    # ---------------------------------------------------------------------------------- Thumb cells
    def low(self):
        return self.r.randrange(6)          # (r6: an address, r7: a small number)

    def thumb_data(self):
        r, a = self.r, self.a
        kind = r.randrange(9)
        if kind == 0:
            a.h(r.randrange(3) << 11 | r.randrange(32) << 6 | r.randrange(8) << 3 | self.low())
        elif kind == 1:
            a.h(0x1800 | r.randrange(4) << 9 | r.randrange(8) << 6 | r.randrange(8) << 3 | self.low())
        elif kind == 2:
            a.h(0x2000 | r.randrange(4) << 11 | self.low() << 8 | r.randrange(256))
        elif kind in (3, 4, 5):
            op = r.randrange(16)
            if op in (2, 3, 4, 7) and r.random() < 0.5:
                a.h(0x2700 | r.choice((0, 1, 31, 32, 33, 64, 255)))     # mov r7, #n
                a.h(0x4000 | op << 6 | 7 << 3 | self.low())
            elif op == 13 and r.random() < 0.5:
                rd = self.low()
                a.tconstant(rd, self.factor())
                a.h(0x4340 | r.randrange(8) << 3 | rd)
            else:
                a.h(0x4000 | op << 6 | r.randrange(8) << 3 | self.low())
        elif kind == 6:
            rd, rm = r.choice((self.low(), 8, 9, 12)), r.choice((r.randrange(8), 8, 9, 12, SP, PC))
            if rd < 8 and rm < 8:
                rm = 8
            a.h(0x4400 | r.randrange(3) << 8 | rd >> 3 << 7 | rm << 3 | rd & 7)
        elif kind == 7:
            a.h(0xA000 | r.randrange(2) << 11 | self.low() << 8 | r.randrange(256))
        else:
            n = r.randrange(1, 32)
            a.h(0xB080 | n)                                             # sub sp, #n; add sp, #n
            a.h(0xB000 | n)

    def thumb_memory(self):
        r, a = self.r, self.a
        kind = r.randrange(6)
        if kind < 2:
            op = r.randrange(8)
            store = op < 3
            size = (4, 2, 1, 1, 4, 2, 1, 2)[op]
            a.tconstant(6, self.address(size) if store or r.random() < 0.6 else self.odd_place())
            a.h(0x2700 | r.randrange(0x80) & (-size if r.random() < 0.8 else -1))
            rd = self.low()
            a.h(0x5000 | op << 9 | (7 << 6 | 6 << 3 if r.randrange(2) else 6 << 6 | 7 << 3) | rd)
        elif kind == 2:
            size, code = r.choice(((4, 0x6000), (1, 0x7000), (2, 0x8000)))
            load = r.randrange(2)
            a.tconstant(6, self.address(size) if not load or r.random() < 0.6 else self.odd_place())
            a.h(code | load << 11 | r.randrange(32) << 6 | 6 << 3 | self.low())
        elif kind == 3:
            n = r.randrange(1, 16)
            a.h(0xB080 | 16)
            a.h(0x9000 | r.randrange(2) << 11 | self.low() << 8 | n)
            a.h(0xB000 | 16)
        elif kind == 4:
            a.tconstant(6, self.address(4))
            regs = r.randrange(1, 64) | (r.random() < 0.1) << 6
            a.h(0xC000 | r.randrange(2) << 11 | 6 << 8 | regs)
        else:
            regs = r.randrange(1, 64)
            a.h(0xB400 | r.randrange(2) << 8 | regs)                    # push and take back in other registers
            count = bin(struct.unpack_from('<H', a.out, len(a.out) - 2)[0] & 0x1FF).count('1')
            other = r.sample(range(6), min(count, 6))
            a.h(0xBC00 | sum(1 << k for k in other))
            if count > len(other):
                a.h(0xB000 | count - len(other))

    def thumb_skip(self):
        name = self.new()
        self.a.tbc(name, self.r.randrange(14))
        for _ in range(self.r.randrange(1, 5)):
            self.thumb_data()
        self.a.label(name)

    def thumb_call(self):
        r, a = self.r, self.a
        label, thumb = r.choice(self.leaves)
        if thumb and r.random() < 0.7:
            a.tbl(label)
            return
        a.tconstant(6, ('t', label) if thumb else label)                # bl to "bx r6", as compilers do it
        a.tbl('by_r6')

    def thumb_half_call(self):
        """The second half of a BL on its own: it goes where LR says, which isn't where the pair goes"""
        r, a = self.r, self.a
        first, second, other, there, done = self.new(), self.new(), self.new(), self.new('t'), self.new('t')
        self.parts.update((there, done))                                # (the finder can't follow half a BL)
        a.tconstant(6, other)
        a.h(0x46B6)                                                     # mov lr, r6
        a.tbc(first, r.randrange(14))
        a.tb(second)
        a.label(first)
        a.h(0xF000)                                                     # bl: to the "add r0" below
        a.label(second)
        a.h(0xF801)
        a.tb(done)
        a.h(0x3001)                                                     # add r0, #1; bx lr
        a.label(other)                                                  # (LR + 2: the "add r1")
        a.h(0x4770)
        a.label(there)
        a.h(0x3103)                                                     # add r1, #3; bx lr
        a.h(0x4770)
        a.label(done)

    def thumb_switch(self):
        r, a = self.r, self.a
        done, cases, table = self.new(), [self.new('c') for _ in range(4)], self.new('t')
        rn = self.low()
        a.h(0x2703)                                                     # mov r7, #3; and r7, rn; cmp r7, #3; bhi
        a.h(0x4007 | rn << 3)
        a.h(0x2F03)
        a.tbc(done, 8)
        a.h(0x00BF)                                                     # lsl r7, r7, #2; ldr r6, =table; ldr r7, [r6, r7]; mov pc, r7
        a.tconstant(6, table)
        a.h(0x59F7)
        a.h(0x46BF)
        a.align()
        a.label(table)
        for c in cases:
            a.fixes.append((len(a.out), 'word', ('t', c)))
            a.w(0)
        for c in cases:
            a.label(c)
            self.thumb_data()
            a.tb(done)
        a.label(done)

    def thumb_system(self):
        r, a = self.r, self.a
        call = r.choice((0x06, 0x06, 0x08, 0x08, 0x0B, 0x0B, 0x05, 0x02))
        if call == 6:
            a.h(0x2700 | r.randrange(1, 256))
            a.h(0x4339)                                                 # orr r1, r7
            a.h(0x4338)
        elif call == 0x0B:
            a.tconstant(0, ROM + 32 * r.randrange(64))
            a.tconstant(1, EWRAM + 0x1000 + 32 * r.randrange(64))
            a.h(0x2200 | r.randrange(1, 40))
        a.h(0xDF00 | call)

    # -------------------------------------------------------------------------------------- program
    def leaf(self, thumb):
        """A small function with one of the usual ways out"""
        a, r = self.a, self.r
        a.align()
        name = self.new('f')
        a.label(name)
        if thumb:
            way = r.randrange(3)
            if way:
                a.h(0xB500 | 1 << r.randrange(4, 6))
                regs = struct.unpack_from('<H', a.out, len(a.out) - 2)[0] & 0xFF
            for _ in range(r.randrange(1, 6)):
                self.thumb_data()
            if way == 0:
                a.h(0x4770)                                             # bx lr
            elif way == 1:
                a.h(0xBC00 | regs)                                      # pop {r4}; pop {r3}; bx r3: back to ARM too
                a.h(0xBC08)
                a.h(0x4718)
            else:
                a.h(0xBC00 | regs)                                      # (pop {pc} stays in Thumb)
                a.h(0xBC40)
                a.h(0x4730)
        else:
            way = r.randrange(3)
            if way:
                a.w(0xE92D4010)
            for _ in range(r.randrange(1, 6)):
                self.arm_data()
            if way == 0:
                a.w(0xE12FFF1E)                                         # bx lr
            elif way == 1:
                a.w(0xE8BD4010)
                a.w(0xE12FFF1E)
            else:
                a.w(0xE8BD0010)
                a.w(0xE49DE004)                                         # ldr lr, [sp], #4
                a.w(0xE12FFF1E)
        a.flush()
        self.leaves.append((name, thumb))

    def arm_part(self, cells):
        choices = [self.arm_data] * 9 + [self.arm_multiply] * 2 + [self.arm_memory] * 6 + [self.arm_block] * 3 + [self.arm_skip] * 2 + [
            self.arm_call] * 2 + [self.arm_switch, self.arm_status, self.arm_waits, self.arm_never, self.arm_user]
        for k in range(cells):
            self.r.choice(choices)()
            if self.r.random() < 0.02:
                self.arm_system()
            if self.r.random() < 0.02:
                self.arm_dma()
            if k % 40 == 39:
                over = self.new()
                self.a.b(over)
                self.a.flush()
                self.a.label(over)

    def thumb_part(self, cells):
        choices = [self.thumb_data] * 10 + [self.thumb_memory] * 7 + [self.thumb_skip] * 2 + [self.thumb_call] * 2 + [self.thumb_switch, self.thumb_half_call]
        for k in range(cells):
            self.r.choice(choices)()
            if self.r.random() < 0.02:
                self.thumb_system()
            if k % 20 == 19:
                over = self.new()
                self.a.tb(over)
                self.a.flush()
                self.a.label(over)

    def program(self):
        a, r = self.a, self.r
        a.b('start')
        a.out += bytes(0xC0 - 4)
        a.out[0xA0:0xAC] = b'TEST PROGRAM'
        a.out[0xB2] = 0x96
        a.label('start')
        a.constant(PTR, 0x03007FFC)                                     # the interrupts' function
        a.constant(0, 'interrupt')
        a.w(0xE5800000 | PTR << 16)
        for at, value in ((0x000, 0x0403 if r.randrange(2) else 0x1F40), (0x004, 0x0038 | 80 << 8), (0x100, 0x00C00000 | 0x10000 - r.randrange(700, 3000)),
                          (0x104, 0x00C10000 | 0x10000 - r.randrange(40, 500)), (0x200, 0x001F), (0x208, 1)):
            a.constant(PTR, IO + at)
            a.constant(1, value)
            a.w(0xE5801000 | PTR << 16 if at >> 8 == 1 else 0xE1C010B0 | PTR << 16)
        for k in range(10):
            a.constant(k, r.getrandbits(32))
        a.w(0xE3A00000 | KEEP << 12)
        a.b('round')
        a.flush()
        a.label('interrupt')                                            # which ones: tell the console and the system
        for word in (0xE3A00301, 0xE2800C02, 0xE5901000, 0xE0011821, 0xE1C010B2, 0xE59F200C, 0xE5D23000, 0xE1833001, 0xE1C230B0, 0xE12FFF1E, 0):
            a.w(word)
        struct.pack_into('<I', a.out, len(a.out) - 4, 0x03007FF8)
        a.label('by_r6')
        a.h(0x4730)
        for _ in range(12):
            self.leaf(bool(r.randrange(2)))
        a.align()
        a.label('ram')                                                  # runs from RAM: a sum, both ways round
        for word in (0xE3A02010, 0xE0800001, 0xE0211000, 0xE2522001, 0x1AFFFFFB, 0xE12FFF1E):
            a.w(word)
        a.label('round')
        left = self.cells
        while left > 0:
            n = min(left, r.randrange(20, 60))
            left -= n
            self.arm_part(n)
            to = self.new('t')
            self.parts.add(to)
            a.constant(TMP, ('t', to))
            a.w(0xE12FFF10 | TMP)
            a.flush()
            a.label(to)
            n = r.randrange(20, 60)
            left -= n
            self.thumb_part(n)
            to = self.new('a')
            self.parts.add(to)
            a.align()
            a.h(0x4778)                                                 # bx pc
            a.h(0x46C0)
            over = self.new()
            a.b(over)
            a.flush()
            a.label(over)
            a.label(to)
        a.constant(0, 'ram')                                            # copy the piece to RAM and call it there
        a.constant(PTR, RAM_CODE)
        a.w(0xE890007E)
        a.w(0xE880007E | PTR << 16)
        a.w(0xE1A0E00F)
        a.w(0xE12FFF10 | PTR)
        a.label('again')                                                # (main.c counter_in() looks for this one)
        a.w(0xE2800001 | KEEP << 16 | KEEP << 12)
        a.b('round')
        return a.finish()


def link_program():
    """A program at the other end of a GameCube's link cable: its interrupt takes a word, works on it and
    puts it out as the answer (main.c talk() knows what must come)"""
    a = Asm(ROM)
    a.b('start')
    a.out += bytes(0xC0 - 4)
    a.out[0xA0:0xAC] = b'TEST LINK   '
    a.out[0xB2] = 0x96
    a.label('start')
    a.constant(1, 'interrupt')
    a.constant(2, 0x03007FFC)
    for word in (0xE5821000,                                            # str r1, [r2]
                 0xE3A00301, 0xE3A01000, 0xE1C010B0,                    # r0 = 04000000; the picture on (one colour)
                 0xE3A01903, 0xE2802F4D, 0xE1C210B0,                    # RCNT = C000: the GameCube's cable
                 0xE3A01040, 0xE2802F50, 0xE1C210B0,                    # JOYCNT: an interrupt for each command
                 0xE3A01080, 0xE2802C02, 0xE1C210B0, 0xE3A01001, 0xE1C210B8):   # IE = the serial port; IME = 1
        a.w(word)
    a.constant(6, PALETTE)
    a.label('loop')
    a.w(0xE2844001)                                                     # add r4, r4, #1
    a.w(0xE02551E4)                                                     # eor r5, r5, r4, ror #3
    a.w(0xE1C670B0)                                                     # strh r7, [r6]: the last word as the picture's colour
    a.b('loop')
    a.flush()
    a.label('interrupt')
    for word in (0xE3A00301, 0xE2802C02, 0xE5921000, 0xE0011821, 0xE1C210B2,    # which one: tell the console
                 0xE2802F50, 0xE1D210B0, 0xE3813040, 0xE1C230B0,                # JOYCNT: taken
                 0xE3110002, 0x012FFF1E,                                        # no word came: back
                 0xE5927010, 0xE227705A, 0xE1A07467, 0xE5827014, 0xE12FFF1E):   # take it, eor #5A, ror #8, answer
        a.w(word)
    return a.finish()


def sleep_program():
    """A program that sleeps: some rounds in which the picture's end wakes it although no interrupt may come through (IME = 0),
    then for good, with nothing switched on that could wake it (main.c must still come to an end). In each round it also
    goes to interrupt mode and comes back by ARM's old CMPP, a comparison that puts the saved status back.
    -> (the ROM, places the finder must be told: no compiler writes a CMPP)"""
    a = Asm(ROM)
    a.b('start')
    a.out += bytes(0xC0 - 4)
    a.out[0xA0:0xAC] = b'TEST SLEEP  '
    a.out[0xB2] = 0x96
    a.label('start')
    for word in (0xE3A00301, 0xE3A01000, 0xE1C010B0,                    # r0 = 04000000; the picture on (one colour)
                 0xE3A01008, 0xE1C010B4,                                # DISPSTAT: tell of each picture's end
                 0xE2802C02, 0xE3A01001, 0xE1C210B0, 0xE3A01000, 0xE1C210B8,    # r2 = 04000200; IE = the picture's end; IME = 0
                 0xE3A04A03, 0xE3A05005):                               # r4 = 12288; r5 = 5 rounds
        a.w(word)
    a.label('work')
    a.w(0xE02771E4)                                                     # eor r7, r7, r4, ror #3
    a.w(0xE2544001)                                                     # subs r4, r4, #1
    a.b('work', NE)
    a.label('round')
    for word in (0xE3A01001, 0xE1C210B2, 0xEF020000, 0xE0877005, 0xE2555001):   # IF: taken; sleep; add r7, r7, r5; subs r5, r5, #1
        a.w(word)
    a.b('good', EQ)
    a.w(0xE321F092)                                                     # msr cpsr_c, #92
    a.w(0xE369F01F)                                                     # msr spsr_fc, #1F
    a.label('back')
    a.w(0xE155F004)                                                     # cmpp r5, r4
    a.label('there')
    a.w(0xE1A0800D)                                                     # mov r8, sp: which mode's?
    a.b('round')
    a.label('good')
    a.w(0xE1C250B0)                                                     # IE = 0
    a.label('asleep')
    a.w(0xEF020000)
    a.b('asleep')
    return a.finish(), [(a.labels[name] - ROM, False) for name in ('back', 'there')]


def ldm_program():
    """LDMDB and LDMDA whose lowest address lies in another region than the base (rev-gba3's test gap, gba_exec.c host_ldm()):
    from 01FFFFFC (nothing there) up to 02000000, and from 04FFFFFC (the end of the registers' area) up to 05000000. What
    such a read gives is what was last on the bus, so the read-ahead words must be set for the lowest address, which only a
    right `first` in host_ldm() does: a `first` 4 bytes off reads in the plain region and gives other numbers than mGBA.
    -> the ROM"""
    a = Asm(ROM)
    a.b('start')
    a.out += bytes(0xC0 - 4)
    a.out[0xA0:0xAC] = b'TEST LDM    '
    a.out[0xB2] = 0x96
    a.label('start')
    for word in (0xE3A00402, 0xE2800004, 0xE9100006,     # r0 = 02000004; ldmdb r0, {r1, r2}: 01FFFFFC, 02000000
                 0xE3A03405, 0xE8130030,                 # r3 = 05000000; ldmda r3, {r4, r5}: 04FFFFFC, 05000000
                 0xE2836004, 0xE9160180,                 # r6 = 05000004; ldmdb r6, {r7, r8}: 04FFFFFC, 05000000
                 0xE0219002, 0xE0299004):                # eor r9, r1, r2; eor r9, r9, r4 (so the numbers are used)
        a.w(word)
    a.b('start')
    return a.finish()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--out', required=True)
    ap.add_argument('--seeds', type=int, default=4)
    ap.add_argument('--first-seed', type=int, default=1)
    ap.add_argument('--cells', type=int, default=700)
    ap.add_argument('--also')
    a = ap.parse_args()
    roms, code = os.path.join(a.out, 'roms'), os.path.join(a.out, 'code')
    os.makedirs(roms, exist_ok=True)
    table, written = [], set()

    def add(name, rom, parts=()):
        path = os.path.join(roms, name + '.gba')
        if not (os.path.exists(path) and open(path, 'rb').read() == rom):
            with open(path, 'wb') as f:
                f.write(rom)
        found = gba_recomp.find_code(rom, list(parts) + gba_recomp.read_missed(os.path.join(a.out, 'missed', name + '.txt')))
        written.update(gba_recomp.recompile(rom, name, code, code=found)[0])
        written.update(gba_recomp.recompile(rom, name + '_every', code, code=found, every=True)[0])
        table.append(name)
    for seed in range(a.first_seed, a.first_seed + a.seeds):
        name = f'random_{seed}'
        maker = Maker(seed, a.cells)
        rom = maker.program()
        # (the finder stops at instructions no compiler writes, and these programs are full of them)
        parts = [(at - ROM, label[0] == 't') for label, at in maker.a.labels.items() if label in ('start', 'round', 'again') or label in maker.parts]
        add(name, rom, parts)
    add('link', link_program())
    add('sleep', *sleep_program())
    add('ldmcross', ldm_program())
    for path in sorted(glob.glob(os.path.join(a.also, '*.gba'))) if a.also else ():
        with open(path, 'rb') as f:
            add('p_' + re.sub(r'\W', '_', os.path.splitext(os.path.basename(path))[0].lower()), f.read())
    for path in glob.glob(os.path.join(code, '*.c')):       # (of programs an earlier run had)
        if path not in written and os.path.basename(path) != 'games.c':
            os.remove(path)
    text = '/* Made by tools/gba_test/make_tests.py */\n#include "gba_test.h"\n'
    text += ''.join(f'const GbaGame* gba_{n}(void);\nconst GbaGame* gba_{n}_every(void);\n' for n in table)
    text += 'const GbaTestGame g_games[] = {\n' + ''.join(f'    {{ "{n}", "{n}.gba", gba_{n}, gba_{n}_every }},\n' for n in table)
    text += '    { 0, 0, 0, 0 },\n};\n'
    gba_recomp.write_if_changed(os.path.join(code, 'games.c'), text)
    print(f'{len(table)} programs in {a.out}')


if __name__ == '__main__':
    main()
