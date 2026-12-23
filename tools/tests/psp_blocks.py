# SPDX-License-Identifier: GPL-3.0-or-later
"""Random PSP programs for the tests: functions with branches of every kind, loops, calls, delay slots
and vector prefixes that cross a branch. They always come back: branches go forward, loops count
down, functions call only later ones. Nothing here comes from a game: the words are random numbers.

  image, starts = program(seed)       1 MB of memory and the functions' addresses
  interpreter=True: also what needs one (a prefix from a register, a prefix left waiting at a block's end)
"""
import random
import struct

import psp_vfpu_cases as made_up
from mips import allegrex, isa, vfpu

BASE, SIZE, CODE = 0x08800000, 0x100000, 0x08801000
RESERVED = (0, 16, 17, 26, 28, 29, 31)      # nothing, two data pointers, the loop counter, gp, stack, return address
_LEAVE_OUT = {'cache', 'syscall', 'break', 'ctc1', *allegrex.interpreted_only()}
_ROWS = [r for r in allegrex.ALLEGREX.rows if not r.flow and r.name not in _LEAVE_OUT]
_VECTOR = {r[0] for r in vfpu.ROWS}
_KINDS = [[r for r in _ROWS if 'VFPU' not in r.needs and 'FPU_S' not in r.needs], [r for r in _ROWS if 'FPU_S' in r.needs],
          [r for r in _ROWS if 'VFPU' in r.needs and not r.name.startswith('vpfx')]]
_USERS = [r for r in _KINDS[2] if r.name not in vfpu.KEEP_PREFIX and r.name[1] != 'v' and r.name != 'vflush']
_BRANCHES = [r for r in allegrex.ALLEGREX.rows if r.flow == 'branch']


class _Writer:
    def __init__(self, rng, interpreter):
        self.rng, self.interpreter = rng, interpreter

    def one(self, rows=None):
        """One instruction that isn't a jump."""
        rng = self.rng
        while True:
            row = rng.choice(rows or _KINDS[rng.choice((0, 0, 0, 1, 1, 2, 2))])
            w = made_up._word(rng, row.name, row.mask, row.match, rng.randrange(4))
            if row.name in made_up._MEMORY:
                w = w & ~(31 << 21) | rng.choice((16, 17)) << 21
            i = isa.decode(w, allegrex.ALLEGREX)
            if i is None or i.op != row.name or any((i.writes | i.delayed) >> r & 1 for r in RESERVED if r):
                continue
            if not self.interpreter and (row.name == 'mtv' and 128 <= w & 0xFF < 131 or row.name == 'vmtvc' and w & 0x7F < 3):
                continue
            return w

    def prefix(self):
        which = self.rng.randrange(3)
        value = self.rng.getrandbits(20)
        return 0xDC000000 | which << 24 | (value & 0xF0F00 | 0xE4 if which < 2 else value & 0xFFF)

    def some(self):
        """A few instructions that belong together (no branch goes between them)."""
        rng = self.rng
        if rng.random() < 0.3:
            return [self.prefix() for _ in range(rng.randrange(1, 3))] + [self.one(_USERS)]
        if self.interpreter and rng.random() < 0.05:
            return [self.prefix()]
        return [self.one() for _ in range(rng.randrange(1, 4))]

    def slot(self, likely):
        """(instructions before the branch, the one in its delay slot)"""
        if self.rng.random() < 0.25 and (self.interpreter or not likely):
            return [self.prefix()], self.one(_USERS)
        if self.interpreter and self.rng.random() < 0.05:
            return [], self.prefix()
        return [], self.one()

    def function(self, at, later):
        """The words of a function at `at`; later: addresses of functions it may call."""
        rng = self.rng
        words = [0x27BDFFF0, 0xAFBF0000]        # addiu sp, sp, -16 / sw ra, 0(sp)
        labels, fixes, calls = [], [], 2
        for _ in range(rng.randrange(4, 14)):
            labels.append(len(words))
            words += self.some()
            kind = rng.random()
            if kind < 0.45:
                row = rng.choice(_BRANCHES)
                before, slot = self.slot(row.likely)
                w = row.match | rng.getrandbits(32) & ~row.mask & 0xFFFF0000
                link = 'link' in row.form
                if link and (not later or not calls):
                    continue
                words += before
                if link:
                    calls -= 1
                    words.append(w | (rng.choice(later) - at >> 2) - len(words) - 1 & 0xFFFF)
                else:
                    fixes.append((len(words), 'branch'))
                    words.append(w)
                words.append(slot)
            elif kind < 0.52:
                before, slot = self.slot(False)
                fixes.append((len(words) + len(before), 'jump'))
                words += before + [2 << 26, slot]
            elif kind < 0.62 and later and calls:
                calls -= 1
                before, slot = self.slot(False)
                to = rng.choice(later)
                if rng.random() < 0.5:
                    words += before + [3 << 26 | to >> 2, slot]
                else:       # lui t9 / addiu t9 / jalr t9
                    words += [0x3C190000 | to + 0x8000 >> 16, 0x27390000 | to & 0xFFFF] + before + [0x0320F809, slot]
            elif kind < 0.72:
                words.append(0x241A0000 | rng.randrange(1, 6))      # addiu k0, zero, n
                top = len(words)        # (no label: a branch to here would count down from anything)
                words += self.some()
                before, slot = self.slot(False)
                words += [0x275AFFFF] + before                      # addiu k0, k0, -1 / bgtz k0
                words += [0x1F400000 | top - len(words) - 1 & 0xFFFF, slot]
        end = len(words)
        labels.append(end)
        for n, kind in fixes:
            target = rng.choice([x for x in labels if x > n + 1])
            words[n] |= target - n - 1 & 0xFFFF if kind == 'branch' else at + 4 * target >> 2 & 0x3FFFFFF
        return words + [0x8FBF0000, 0x03E00008, 0x27BD0010]         # lw ra, 0(sp) / jr ra / addiu sp, sp, 16


def program(seed, interpreter=False, functions=12, room=256):
    rng = random.Random(seed)
    writer = _Writer(rng, interpreter)
    image = bytearray(SIZE)
    starts = [CODE + n * room * 4 for n in range(functions)]
    for n, at in enumerate(starts):
        words = writer.function(at, starts[n + 1:])
        assert len(words) <= room, len(words)
        struct.pack_into(f'<{len(words)}I', image, at - BASE, *words)
    return bytes(image), starts
