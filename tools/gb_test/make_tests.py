#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes the Game Boy programs recomparch_gb_test runs, and their recompiled code.

The programs are ours: random but repeatable (one per seed), written by the small assembler below.
They hold no Nintendo code, data or logo. Each one keeps every part of the console busy while it
runs random instructions: calls into other ROM banks, code copied to RAM, sprite DMA from HRAM,
timer / picture / serial interrupts at any moment, HALT, EI and DI, reads of changing hardware
registers, picture and sound register writes in the middle of lines, jump tables.

Usage:
  python tools/gb_test/make_tests.py --out <folder> [--seeds 6] [--size 90] [--roms <folder of .gb files>]
      [--missed <file>]
Output: roms/*.gb, code/*.c, code/games.c (the table main.c runs). --roms also takes other test
programs (.gb files): local use only, for freely licensed test suites such as mooneye-test-suite.
--missed: what `recomparch_gb_test --missed <file>` wrote: the places the code finder hadn't seen,
compiled this time (what the hub will do by itself after a game was played).
"""
import argparse
import os
import random
import re
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'gameboy'))
import gb_recomp  # noqa: E402


class Asm:
    """Bytes at an address, with labels that may be used before they are set"""

    def __init__(self, org):
        self.org, self.out, self.labels, self.fix = org, bytearray(), {}, []

    def pc(self):
        return self.org + len(self.out)

    def db(self, *b):
        self.out += bytes(x & 0xFF for x in b)

    def label(self, name):
        self.labels[name] = self.pc()

    def abs(self, op, target):
        """An instruction with a 16-bit address: a number or a label"""
        self.db(op, 0, 0)
        self.fix.append((len(self.out) - 2, target, 'abs'))

    def rel(self, op, target):
        self.db(op, 0)
        self.fix.append((len(self.out) - 1, target, 'rel'))

    def done(self):
        for at, target, kind in self.fix:
            v = self.labels[target] if isinstance(target, str) else target
            if kind == 'abs':
                self.out[at:at + 2] = bytes((v & 0xFF, v >> 8))
            else:
                d = v - (self.org + at + 1)
                assert -128 <= d <= 127, (target, d)
                self.out[at] = d & 0xFF
        return bytes(self.out)


IO_READ = [0x00, 0x01, 0x02, 0x04, 0x05, 0x06, 0x07, 0x0F, 0x10, 0x11, 0x12, 0x14, 0x16, 0x19, 0x1A, 0x1C, 0x21,
           0x24, 0x25, 0x26, 0x30, 0x35, 0x40, 0x41, 0x42, 0x43, 0x44, 0x45, 0x47, 0x4A, 0x4B]
IO_WRITE = [0x01, 0x04, 0x05, 0x06, 0x10, 0x11, 0x12, 0x13, 0x14, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x1B, 0x1C, 0x1D,
            0x1E, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x30, 0x3F, 0x42, 0x43, 0x45, 0x47, 0x48, 0x49, 0x4A, 0x4B]
# one-byte instructions on registers only (BC is kept for loops)
PLAIN = ([0x07, 0x0F, 0x17, 0x1F, 0x27, 0x2F, 0x37, 0x3F, 0x13, 0x1B, 0x23, 0x2B, 0x09, 0x19, 0x29, 0x39] +
         [r << 3 | k for r in (2, 3, 4, 5, 7) for k in (4, 5)] +
         [0x40 | d << 3 | s for d in (2, 3, 4, 5, 7) for s in (0, 1, 2, 3, 4, 5, 7)] +
         [0x80 | o << 3 | s for o in range(8) for s in (0, 1, 2, 3, 4, 5, 7)])
RAM_CODE = 0xC800
DMA_CODE = 0xFF80
DMA_PAGE = 0xD000
SWAP_CODE = 0x7F00
BANKS = 8


def body(a, rng, n, tag, depth=0):
    """n random steps"""
    for i in range(n):
        k = rng.random()
        t = f'{tag}_{i}'
        if k < 0.42:
            a.db(rng.choice(PLAIN))
        elif k < 0.50:
            a.db(0xC6 | rng.randrange(8) << 3, rng.randrange(256))
        elif k < 0.58:
            a.db(0xCB, rng.randrange(256) & 0xF8 | rng.choice((2, 3, 4, 5, 7)))
        elif k < 0.68:                                     # memory, through a pointer to work RAM
            a.abs(0x21, rng.randrange(0xC000, 0xC700))
            a.db(*rng.choice(((0x77,), (0x7E,), (0x34,), (0x35,), (0x22,), (0x2A,), (0x32,), (0x3A,), (0x86,), (0x9E,),
                              (0xCB, 0x06 | rng.randrange(32) << 3), (0x36, rng.randrange(256)), (0x72,), (0x5E,))))
        elif k < 0.72:
            a.db(0xF0, rng.choice(IO_READ))
        elif k < 0.76:
            a.db(0xE0, rng.choice(IO_WRITE))
        elif k < 0.78:                                     # picture settings mid-frame, the picture stays on
            a.db(0x3E, 0x80 | rng.randrange(128), 0xE0, 0x40)
        elif k < 0.80:                                     # video and sprite memory, blocked or not
            a.abs(0x21, rng.choice((rng.randrange(0x8000, 0xA000), rng.randrange(0xFE00, 0xFEA0))))
            a.db(*rng.choice(((0x77,), (0x7E,), (0x34,), (0x2A,), (0x22,))))
        elif k < 0.83:
            p = rng.choice((0xC5, 0xD5, 0xE5, 0xF5))
            a.db(p, rng.choice(PLAIN), rng.choice((0xD1, 0xE1, 0xF1)))
        elif k < 0.85:
            a.db(0xF8, rng.randrange(256))
        elif k < 0.86:
            a.db(0xE8, 0xFC, 0xE8, 0x04)
        elif k < 0.90:                                     # skip something, or not
            a.rel(rng.choice((0x18, 0x20, 0x28, 0x30, 0x38)), t)
            a.db(*(rng.choice(PLAIN) for _ in range(rng.randrange(1, 5))))
            a.label(t)
        elif k < 0.915:
            a.abs(rng.choice((0xC3, 0xC2, 0xCA, 0xD2, 0xDA)), t)
            a.db(rng.choice(PLAIN))
            a.label(t)
        elif k < 0.93 and depth == 0:                      # a loop
            a.db(0xC5, 0x06, rng.randrange(2, 9))
            a.label(t)
            body(a, rng, 4, t, 1)
            a.db(0x05)
            a.abs(0xC2, t)
            a.db(0xC1)
        elif k < 0.94:
            a.db(0xC7 | rng.randrange(1, 7) << 3)
        elif k < 0.95:
            a.abs(rng.choice((0xCD, 0xC4, 0xCC, 0xD4, 0xDC)), RAM_CODE)
        elif k < 0.955:
            a.abs(0xCD, DMA_CODE)
        elif k < 0.965:
            a.db(0x76, 0x00)                               # interrupts are on and the picture runs: it wakes
        elif k < 0.98:
            a.db(0xF3, rng.choice(PLAIN), 0xFB)
        elif k < 0.99:                                     # a jump table's jump
            a.abs(0x21, t)
            a.db(0xE9, 0x00, 0x00)
            a.label(t)
        elif k < 0.994:                                    # the wave channel, stopped at a random moment: what stays
            a.db(0x3E, 0x80, 0xE0, 0x1A, 0x3E, 0x20, 0xE0, 0x1C)      # in it depends on the program counter
            a.db(0x3E, 0xF0 | rng.randrange(16), 0xE0, 0x1D, 0x3E, 0x87, 0xE0, 0x1E)
            a.db(*([0x00] * rng.randrange(12)), 0xAF, 0xE0, 0x1A)
        elif k < 0.996 and depth == 0:                     # sprite DMA started from ROM code: until it ends the
            a.db(0xF3, 0x3E, DMA_PAGE >> 8, 0xE0, 0x46)    # processor gets the DMA's bytes in place of its program
            a.db(*(rng.choice(PLAIN) for _ in range(170)), 0xFB)
        else:
            a.abs(0x08, rng.randrange(0xC000, 0xC700))


def make_rom(seed, size):
    rng = random.Random(seed)
    mbc5 = seed % 2 == 0
    banks = {}
    entry = {}
    for b in range(1, BANKS):
        a = Asm(0x4000)
        entry[b] = []
        for r in range(4):
            entry[b].append(a.pc())
            body(a, rng, size, f'b{b}r{r}')
            a.db(rng.choice((0xC9, 0xC9, 0xD9)))
        banks[b] = a.done()
    a = Asm(0)
    for v in range(8):                                     # RST: a few instructions and back
        a.db(*(rng.choice(PLAIN) for _ in range(5)), 0xC9, 0, 0)
    for v in range(5):
        a.abs(0xC3, 'irq')
        a.db(0, 0, 0, 0, 0)
    a.db(*([0] * (0x100 - a.pc())))
    a.db(0x00)
    a.abs(0xC3, 'main')
    a.db(*([0] * (0x147 - a.pc())))                        # no logo: our start-up program doesn't look
    a.db(0x1B if mbc5 else 0x03, 0x02, 0x02)               # the mapper, 128 KB, 8 KB of RAM
    a.db(*([0] * (0x150 - a.pc())))
    a.label('irq')
    a.db(0xF5, 0xE5)
    a.abs(0x21, 0xC7F0)
    a.db(0x34, 0xF0, 0x41, 0xF0, 0x44, 0xE0, 0x43, 0xE1, 0xF1, 0xD9)
    a.label('main')
    a.db(0xF3)
    a.abs(0x31, 0xDFF0)
    for src, dst, n in (('ramcode', RAM_CODE, 32), ('dmacode', DMA_CODE, 12), ('dmapage', DMA_PAGE, 160)):
        a.abs(0x21, src)
        a.abs(0x11, dst)
        a.db(0x06, n)
        a.label(src + '_copy')
        a.db(0x2A, 0x12, 0x13, 0x05)
        a.rel(0x20, src + '_copy')
    a.db(0x3E, rng.randrange(256), 0xE0, 0x06, 0x3E, 4 | rng.randrange(4), 0xE0, 0x07)
    a.db(0x3E, rng.randrange(154), 0xE0, 0x45, 0x3E, rng.choice((0x08, 0x20, 0x40, 0x68)), 0xE0, 0x41)
    a.db(0x3E, 0x80, 0xE0, 0x26, 0x3E, 0x77, 0xE0, 0x24, 0x3E, 0xFF, 0xE0, 0x25)
    a.db(0x3E, 0x81, 0xE0, 0x02, 0x3E, 0x0F, 0xE0, 0xFF, 0xAF, 0xE0, 0x0F, 0xFB)
    a.label('loop')
    calls = [(b, e) for b in entry for e in entry[b]]
    rng.shuffle(calls)
    for i, (b, e) in enumerate(calls):
        if i % 3:
            a.db(0x3E, b)
            a.abs(0xEA, 0x2000 + rng.randrange(0x1000))
            a.abs(0xCD, e)
        else:                                              # the bank from a variable: not visible ahead
            a.db(0x3E, b)
            a.abs(0xEA, 0xC7F1)
            a.abs(0xCD, 'farcall')
            a.abs(0xCD, e)
    for b in range(1, BANKS):                              # code that swaps its own bank away and goes on in the other
        a.db(0x3E, b)
        a.abs(0xEA, 0x2000)
        a.db(0x3E, rng.randrange(1, BANKS))
        a.abs(0xCD, SWAP_CODE)
    a.db(0x3E, 0x81, 0xE0, 0x02)
    a.abs(0xC3, 'loop')
    a.label('farcall')
    a.abs(0xFA, 0xC7F1)
    a.abs(0xEA, 0x2100)
    a.db(0xC9)
    a.label('ramcode')
    a.db(*(rng.choice(PLAIN) for _ in range(30)), 0xC9, 0x00)
    a.label('dmacode')                                     # start the copy and wait it out
    a.db(0xF3, 0x3E, 0xC0, 0xE0, 0x46, 0x3E, 0x28, 0x3D, 0x20, 0xFD, 0xFB, 0xC9)
    a.label('dmapage')                                     # one-byte instructions too
    a.db(*(rng.choice(PLAIN) for _ in range(160)))
    rom = bytearray(0x4000 * BANKS)
    low = a.done()
    assert len(low) <= 0x4000
    rom[:len(low)] = low
    for b, data in banks.items():
        assert len(data) <= 0x3F00, len(data)
        rom[b * 0x4000:b * 0x4000 + len(data)] = data
        swap = bytes([0xEA, 0x00, 0x21]) + bytes(rng.choice(PLAIN) for _ in range(8)) + b'\xc9'
        rom[b * 0x4000 + 0x3F00:b * 0x4000 + 0x3F00 + len(swap)] = swap
    return bytes(rom)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--out', required=True)
    ap.add_argument('--seeds', type=int, default=6)
    ap.add_argument('--size', type=int, default=90)
    ap.add_argument('--roms')
    ap.add_argument('--missed')
    a = ap.parse_args()
    roms, code = os.path.join(a.out, 'roms'), os.path.join(a.out, 'code')
    os.makedirs(roms, exist_ok=True)
    os.makedirs(code, exist_ok=True)
    games = []
    if a.roms:
        for folder, _, names in sorted(os.walk(a.roms)):
            for n in sorted(names):
                if n.endswith('.gb'):
                    path = os.path.join(folder, n)
                    games.append((os.path.relpath(path, a.roms).replace('\\', '/'), open(path, 'rb').read()))
    else:
        games = [(f'soak{s}.gb', make_rom(s, a.size)) for s in range(1, a.seeds + 1)]
    missed, title = {}, None
    if a.missed:
        with open(a.missed, encoding='utf-8') as f:
            for line in f:
                if line.startswith('# '):
                    title = line[2:].strip()
                elif ':' in line:
                    bank, addr = (int(x, 16) for x in line.split(':'))
                    missed.setdefault(title, []).append((bank * 0x4000 + (addr & 0x3FFF), bank or None))
    decls, rows = [], []
    for title, rom in games:
        name = re.sub(r'\W', '_', title[:-3])
        with open(os.path.join(roms, name + '.gb'), 'wb') as f:
            f.write(rom)
        _, prog, funcs = gb_recomp.recompile(rom, name, code, missed.get(title, ()))
        decls.append(f'const GbrGame* gbr_{name}(void);')
        rows.append(f'    {{ "{title}", "{name}.gb", gbr_{name} }},')
        if not a.roms:
            print(f'{title}: {len(prog.code)} instructions, {len(funcs)} functions')
    gb_recomp.write_if_changed(os.path.join(code, 'games.c'), '#include "gb_test.h"\n' + '\n'.join(decls) +
                               '\nconst GbTestGame g_games[] = {\n' + '\n'.join(rows) + '\n    { 0, 0, 0 }\n};\n')
    print(f'{len(games)} programs in {a.out}')


if __name__ == '__main__':
    main()
