# SPDX-License-Identifier: GPL-3.0-or-later
"""Random ARM programs for test_same_arm.py, aimed at everything tools/arm/flow.py decides: idioms of every compiler's
switches, calls and returns with small random changes, pieces of the repository's own compiled test programs with faults
put in, exception tables, tables of pointers and labels, filler, code of the other state.

  program(rng, bases) -> (arch name, image, entries, options of discover())        python tools/blood/arm_programs.py --help
"""
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
from arm import flow, isa  # noqa: E402

SP, LR, PC = 13, 14, 15


def bases():
    """The compiled programs of tools/tests: [(name, entry, segments)]"""
    out = []
    for file in ('arm_programs.txt', 'arm_far.txt'):
        with open(os.path.join(HERE, '..', 'tests', file), encoding='utf-8') as fp:
            for line in fp:
                word, *rest = line.split()
                if word == 'program':
                    out.append((rest[0], int(rest[1], 16), []))
                elif word in ('code', 'const', 'data'):
                    data = bytes(int(rest[1][1:])) if rest[1][0] == 'z' else bytes.fromhex(rest[1])
                    out[-1][2].append((int(rest[0], 16), data, word == 'code', word != 'data'))
    return out


# words (value, the bits left to chance) around the instructions with few encodings
RARE = [(0xF57FF000, 0xFF), (0xF1000000, 0xF1FFFF), (0x0320F000, 0xF04000FF), (0x012FFF10, 0xF000002F), (0x010F0000, 0xF040FFFF), (0x0120F000, 0xF04F00FF),
        (0x01800F90, 0xF07FF00F), (0x00400090, 0xF00FFF0F), (0x06B00070, 0xF0FFFFFF), (0x06800010, 0xF0FFFFEF), (0x06000F10, 0xF07FF0EF), (0x07000010, 0xF0FFFFEF),
        (0x0E000A00, 0xF0FFF1FF), (0x0EB00A40, 0xF04FF1BF), (0x0C000A00, 0xF1FFF1FF), (0x0E000A10, 0xF0FFFFFF), (0x0E100F10, 0xF00FFFFF), (0xEE100F10, 0x000FFFFF),
        (0x0E000B10, 0xF0FFF0EF), (0xF2000000, 0x01FFFFFF), (0xF2800010, 0x017FFFEF), (0xF3B00000, 0x004FFFFF), (0xF2800040, 0x017FFFBF), (0xF4000000, 0x00EFFFFF),
        (0xF5500000, 0x0AAFFFFF), (0xF4500000, 0x03BFFFFF), (0x016F0F10, 0xF000F00F), (0x01200030, 0xF00FFFCF), (0x01000050, 0xF06FFF0F), (0x01000080, 0xF06FFF6F),
        (0x000000D0, 0xF1EFFF2F), (0x0C400000, 0xF01FFFFF), (0x07A00050, 0xF05FFFAF), (0x07C00010, 0xF01FFF8F), (0x06FF0F30, 0xF000F00F), (0x00600090, 0xF00FFF0F),
        (0x03000000, 0xF04FFFFF), (0x00000090, 0xF1FFFF6F), (0x01000090, 0xF0FFFF0F), (0x0EB20A40, 0xF04DF1BF), (0x0EBA0A40, 0xF045F1BF),
        (0x0E000B00, 0xF0BF7F4F), (0x0EB00B40, 0xF0037F87), (0x0EE10A10, 0xF010F000), (0x0EF10A10, 0xF000F000), (0x0EF1FA10, 0xF0000000), (0x0EF00A10, 0xF000F000), (0x0E0D0F50, 0xF010F020), (0x0E070F9A, 0xF000F020),
        (0x0E070F95, 0xF000F000), (0xF3B00000, 0x004FF7EF), (0xF3B20000, 0x004DF0EF), (0xF3B30400, 0x004CF3EF)]
RARE_WIDE = [(0xF3AF8000, 0xFF), (0xF3BF8F00, 0x7F), (0xF3EF8000, 0xF0F), (0xF3808000, 0x1F0FFF), (0xF7F0A000, 0xF0FFF), (0xFA00F000, 0x1FF0FFF), (0xFB000000, 0x1FFFFFF),
             (0xE8000000, 0x1FFFFFF), (0xEA000000, 0x1FFFFFF), (0xF0000000, 0x7FFFFFF), (0xF0008000, 0x7FFFFFF), (0xF8000000, 0x1FFFFFF), (0xF8000800, 0x1FFFFFF),
             (0xEE000A00, 0xFFF1FF), (0xEC000A00, 0x1FFF1FF), (0xEF000000, 0x10FFFFFF), (0xEF800010, 0x107FFFEF), (0xFFB00000, 0x4FFFFF), (0xF9000000, 0xEFFFFF),
             (0xEE100F10, 0xFFFFF), (0xE8D0F000, 0xF0FFF), (0xFA90F080, 0x6FFF3F), (0xEAC00000, 0xF7FFF), (0xF3000000, 0x4FF7FFF), (0xF8100000, 0x18FFFFF), (0xE8500F00, 0xFF0FF),
             (0xEEE10A10, 0x10F000), (0xEEF10A10, 0xF000), (0xEEF1FA10, 0), (0xEEF00A10, 0xF000), (0xEE0D0F50, 0x10F020), (0xEE070F9A, 0xF020), (0xFFB00000, 0x4FF7EF), (0xE8D0F000, 0xF001F)]


def some_words(rng, n, rare):
    """Random words, words of the rare kinds, and words with 15 and 13 in many of their register fields"""
    out = []
    for _ in range(n):
        k = rng.random()
        w = rng.getrandbits(32)
        if k > .3:
            value, free = rng.choice(rare)
            w = value | w & free
        if rng.random() < .4:
            w = w & ~(15 << 28) | (14 if rng.random() < .7 else 15) << 28 if rare is RARE else w
        for low in (0, 4, 8, 12, 16):
            if rng.random() < .12:
                w = w & ~(15 << low) | rng.choice((15, 13, 14, 0, 1)) << low
        out.append(w)
    return out


def every_kind(rng, arch, size, thumb):
    """Code of one path through instructions of every kind, only a few of them jumps that are always taken"""
    out = bytearray()
    while len(out) < size:
        if not thumb:
            w, = some_words(rng, 1, RARE)
            if rng.random() < .5:
                w |= 0xE0000000
            insn, piece = isa.decode(w, False, arch), struct.pack('<I', w)
        else:
            w = rng.getrandbits(16)
            if 'THUMB2' in arch and rng.random() < .7:
                w, = some_words(rng, 1, RARE_WIDE)
                if w >> 27 == 31 or w >> 28 >= 14:
                    insn, piece = isa.decode_at(lambda a: w >> 16 if a == 0 else w & 0xFFFF, None, 0, True, arch), struct.pack('<2H', w >> 16, w & 0xFFFF)
                else:
                    continue
            else:
                insn, piece = isa.decode_at(lambda a: w if a == 0 else 0, None, 0, True, arch), struct.pack('<H', w)
                if w >= 0xE800:
                    continue
        if insn is None or not flow._is_ordinary(insn):
            continue
        if (insn.flow or insn.op == 'IT') and (not isa.conditional(insn) or insn.op == 'IT') and rng.random() < .8:
            continue
        out += piece
    out += struct.pack('<H', 0x4770) * 2 if thumb else struct.pack('<I', 0xE12FFF1E if 'THUMB' in arch else 0xE1A0F00E)
    return bytes(out)


class Arm:
    """Words of ARM code"""
    step = 4

    def __init__(self, rng, size, arch):
        self.rng, self.size, self.arch = rng, size, arch
        self.words = []
        self.fixups = []

    @property
    def here(self):
        return 4 * len(self.words)

    def w(self, *words):
        for x in words:
            self.words.append(x & 0xFFFFFFFF)

    def reg(self):
        return self.rng.randrange(8)

    def cond(self, usual=14):
        return self.rng.randrange(14) if self.rng.random() < .06 else usual

    def data(self, op, rd, rn, operand, s=0, cond=14):
        self.w(self.cond(cond) << 28 | op << 21 | s << 20 | rn << 16 | rd << 12 | operand)

    def number(self, n):
        return 1 << 25 | n & 0xFF

    def branch(self, to, link=0, cond=14):
        self.w(cond << 28 | (0xB if link else 0xA) << 24 | (to - self.here - 8 >> 2) & 0xFFFFFF)

    def place(self, near=False):
        """Somewhere in the program"""
        if near or self.rng.random() < .6:
            return max(0, min(self.size - 4, self.here + 4 * self.rng.randrange(-20, 40)))
        return 4 * self.rng.randrange(self.size // 4)

    def table_row(self, n):
        return [self.here + 4 * self.rng.randrange(n, n + 30) for _ in range(n)]

    def limit(self, r, n):
        """CMP, and the branch that leaves"""
        self.data(10, 0, r, self.number(n), s=1)
        if self.rng.random() < .2:
            self.ordinary()
        self.branch(self.here + 4 * self.rng.randrange(4, 40), cond=self.rng.choice((8, 8, 2, 2, 9)))

    def ordinary(self):
        rng, k = self.rng, self.rng.randrange(14)
        a, b, c = self.reg(), self.reg(), self.reg()
        if k < 3:
            self.data(rng.choice((0, 1, 2, 3, 4, 5, 6, 12, 13, 14, 15)), a, 0, rng.choice((self.number(rng.randrange(256)), c, c | rng.randrange(1, 32) << 7 | rng.randrange(4) << 5)))
            if self.words[-1] >> 21 & 15 not in (13, 15):
                self.words[-1] |= b << 16
        elif k == 3:
            self.w(0xE5900000 | rng.randrange(2) << 20 | b << 16 | a << 12 | 4 * rng.randrange(32))
        elif k == 4:            # a literal
            to = max(0, min(self.here + 8 + 4 * rng.randrange(60), self.size - 4))
            self.w(0xE59F0000 | a << 12 | max(0, to - self.here - 8))
        elif k == 5:            # what is kept on the stack
            self.w(0xE58D0000 | a << 12 | 4 * (b & 3))
            if rng.random() < .7:
                self.w(0xE59D0000 | c << 12 | 4 * (b & 3))
        elif k == 6:            # ADR, and maybe a store there
            self.w((0xE28F0000 if rng.random() < .7 else 0xE24F0000) | a << 12 | 4 * rng.randrange(64))
            if rng.random() < .4:
                self.w(rng.choice((0xE5800000, 0xE5C00000, 0xE8A00006, 0xE0C000B4, 0xE1C000F0, 0xE8000006, 0xE9200006, 0xED800A04, 0xE1000091, 0xE5A00004)) | a << 16 | (b & 6) << 12)
        elif k == 7:
            self.w(rng.choice((0xE8900000, 0xE8800000, 0xE9100000, 0xE8B00000)) | b << 16 | rng.randrange(1, 256) & ~(1 << b) | 0x100)
        elif k == 8:
            self.w(rng.choice((0xE1D000B0, 0xE1C000B0, 0xE1D000D0, 0xE1D000F0, 0xE7D00000, 0xE19000B0)) | b << 16 | a << 12)
        elif k == 9:
            self.w(rng.choice((0xE12FFF30, 0xE1A0E00F, 0xEF000000, 0xE10F0000, 0xE128F000, 0xE7F000F0, 0xE1200070, 0xEE1D0F70, 0xE320F000)) | (a if rng.random() < .3 else 0))
        elif k == 10:
            self.w(0xE3000000 | a << 12 | rng.randrange(0x1000), 0xE3400000 | a << 12 | rng.choice((0x10, 0x20, 0)))
        elif k == 11:
            self.w(rng.choice((0xEEF1FA10, 0xEEB40A60, 0xEE000A10 | a << 12, 0xECB00A02 | a << 16, 0xE6EF0070 | a << 12 | b, 0xE7E30050 | a << 12 | b)))
        elif k == 12:
            self.w(0xE0000090 | a << 16 | b << 8 | c)
        else:
            self.data(13, a, 0, b)

    def idiom(self):
        rng, k = self.rng, self.rng.randrange(38)
        r, t = rng.sample(range(8), 2)
        n = rng.choice((1, 2, 3, 4, 7, 8, 15))
        if k == 0:              # a table of branches
            self.limit(r, n)
            self.data(4, PC, PC, r | 2 << 7)
            self.ordinary()
            for to in self.table_row(n + 1):
                self.branch(to)
        elif k == 1:            # a table of addresses
            if rng.random() < .5:
                self.data(10, 0, r, self.number(n), s=1)
                self.w(0x979FF100 | r)
                self.branch(self.place(True))
            else:
                self.limit(r, n)
                self.w(0xE79FF100 | r)
                self.w(0)
            self.fixups += [(self.here + 4 * i, to, 0) for i, to in enumerate(self.table_row(n + 1))]
            self.w(*[0] * (n + 1))
        elif k == 2:            # the table's address is in a register, maybe long before
            self.w(0xE28F0000 | t << 12 | 4 * rng.randrange(4, 40))
            at = self.here + 4 + (self.words[-1] & 0xFFF)
            for _ in range(rng.choice((0, 0, 2, 30))):
                self.ordinary()
            self.limit(r, n)
            self.w(rng.choice((0xE790F100, 0xE7900100 | r << 12)) | t << 16 | r)
            if not self.words[-1] >> 12 & 8:
                self.w(0xE12FFF10 | r if rng.random() < .5 else 0xE1A0F000 | r)
            self.fixups += [(at + 4 * i, self.here + 4 * rng.randrange(n + 20), 0) for i in range(n + 1)]
        elif k == 3:            # distances of bytes or halfwords
            self.limit(r, n)
            self.w(0xE28F0000 | t << 12 | 8)
            self.w(0xE7D00000 | t << 16 | t << 12 | r if rng.random() < .5 else 0xE08F0080 | t << 12 | r)
            self.w(0xE08FF100 | t)
            self.w(0)
            self.w(int.from_bytes(bytes(rng.randrange(2 * n + 4) for _ in range(4)), 'little'), int.from_bytes(bytes(rng.randrange(20) for _ in range(4)), 'little'))
        elif k == 4:            # masked: no comparison
            self.w(rng.choice((0xE2000000 | n, 0xE7E20050 | (n & 3) << 16, 0xE1A00EA0, 0xE2000038, 0xE2000FFF)) & ~(15 << 16) | (0 if False else r << 16) | t << 12 if rng.random() < .6 else 0xE1A00EA0 | t << 12 | r)
            if rng.random() < .3:
                self.w(0xE2600000 | t << 16 | t << 12 | rng.choice((52, 60)))
                self.w(0xE08FF000 | t)
            else:
                self.w(rng.choice((0xE08FF100, 0xE79FF100)) | t)
            self.w(0xE1A00000)
            for to in self.table_row(n + 1):
                if rng.random() < .5:
                    self.branch(to)
                else:
                    self.fixups.append((self.here, to, 0))
                    self.w(0)
        elif k == 5:            # a row of steps
            self.w(0xE2600000 | r << 16 | r << 12 | rng.choice((32, 8, 16)))
            if rng.random() < .5:
                self.w(0xE0800080 | r << 16 | r << 12 | r)
            self.w(0xE08FF100 | r)
            self.w(0xE1A00000)
            for _ in range(rng.randrange(2, 40)):
                self.w(0xE1500F80 | t << 16 | (len(self.words) & 31) << 7, 0xE0A00000 | t << 16 | t << 12, 0x20400F80)
            self.w(0xE12FFF1E)
        elif k == 6:            # a call written as two
            self.w(rng.choice((0xE1A0E00F, 0xE1A0E00F, 0xE28FE004, 0xE28FE000)))
            self.w(rng.choice((0xE12FFF10, 0xE1A0F000, 0xE590F004)) | r)
        elif k == 7:
            self.w(0xE92D0000 | rng.randrange(256) | 0x4000)
        elif k == 8:
            self.w(rng.choice((0xE8BD8010, 0xE8BD80F0, 0xE12FFF1E, 0xE49DF004, 0x012FFF1E, 0xE1A0F00E, 0xE59DF000)))
        elif k == 9:
            self.w(0xE8BD0008, 0xE12FFF13)
        elif k in (10, 11, 12):
            self.branch(self.place(), link=1, cond=self.cond())
        elif k in (13, 14):
            self.branch(self.place(), cond=self.cond(rng.choice((14, 0, 1, 10, 3))))
        elif k == 15:           # a call, and then something else than code
            self.branch(self.place(), link=1)
            self.w(*rng.choice(((0xFFFFFFFF,), (0x00000041,), (0,), (0xE1A00000, 0x12345678), (0x0000B510,), (0x4770B510,))))
        elif k == 16 and 'BLX' in self.arch:
            self.w(0xFA000000 | rng.getrandbits(1) << 24 | (self.place() - self.here - 8 >> 2) & 0xFFFFFF)
        elif k == 17:           # far away, always the same
            self.w(0xE59FC000, rng.choice((0xE12FFF1C, 0xE1A0F00C)))
            self.fixups.append((self.here, self.place(), rng.randrange(2)))
            self.w(0)
        elif k == 18:
            self.w(0xE51FF004)
            self.fixups.append((self.here, self.place(), rng.randrange(2)))
            self.w(0)
        elif k == 19:           # labels
            for _ in range(rng.randrange(4, 9)):
                self.fixups.append((self.here, self.here + 4 * rng.randrange(-30, 60), rng.random() < .1))
                self.w(0)
        elif k == 20:
            self.w(*[rng.choice((0, 0xE1A00000, 0xE320F000))] * rng.randrange(1, 5))
        elif k == 21:           # armcc's helper: it reads the table behind its call
            at = self.here
            self.w(0xE55EC001, 0xE1530 << 12 | 12, 0x37DE3003, 0x27DE300C, 0xE08EC083, 0xE12FFF1C)
            self.limit(3, n)
            self.branch(at, link=1)
            self.w(int.from_bytes(bytes([n, *(rng.randrange(20) for _ in range(3))]), 'little'), rng.getrandbits(32) & 0x0F0F0F0F, rng.getrandbits(32) & 0x0F0F0F0F)
        elif k == 22:           # answers in the flags
            at = self.here
            for _ in range(rng.choice((0, 0, 3, 5, 8))):
                self.data(13, 0, 0, 1)
            self.w(*rng.choice(((0xE1500001, 0xE12FFF1E), (0xE1500001, 0x912FFF1E, 0xE1500001, 0xE12FFF1E), (0xE1500001, 0x02800001, 0xE12FFF1E), (0xE2900001, 0xE12FFF1E))))
            self.branch(at, link=1)
            self.w(rng.choice((0x00000041, 0x01A00001, 0x00811002)))
        elif k == 23:
            self.w(0xE1A00000 | r << 12 | t, 0xE3500000 | r << 16 | n)
        elif k == 24:           # a loop around a switch
            self.w(0xE28F0000 | t << 12 | 32)
            top = self.here
            self.w(0xE4D00001 | 6 << 16 | r << 12)
            self.limit(r, n)
            self.w(0xE790F100 | t << 16 | r)
            for _ in range(3):
                self.ordinary()
            self.fixups += [(self.here + 4 * i, self.here + 4 * rng.randrange(n + 1, n + 12), 0) for i in range(n + 1)]
            self.w(*[0] * (n + 1))
            for _ in range(rng.choice((1, 8))):
                self.ordinary()
            if rng.random() < .6:
                self.w(rng.choice((0x07F000F0, 0x07F000F0, 0x012FFF33, 0xEF000000, 0x0B000001, 0x03A00000 | t << 12, 0xE1A00000 | t << 12 | t)))
            self.branch(top, cond=self.cond())
        elif k == 25:           # MOVW: a limit that doesn't fit
            self.w(0xE3000000 | t << 12 | rng.choice((3, 5, 1003, 1023, 1023, 1024)), 0xE1500000 | r << 16 | t)
            self.branch(self.here + 40, cond=8)
            self.w(0xE08FF100 | r, 0xE1A00000)
            for to in self.table_row(8):
                self.branch(to)
        elif k in (26, 27, 28):     # few values, and what happens to them depends on a comparison
            self.w(0xE2000000 | r << 16 | t << 12 | rng.choice((3, 7, 7, 15)))
            for _ in range(rng.randrange(1, 4)):
                other = rng.choice((t, r))
                self.w(rng.choice((0xE3500000 | t << 16 | n, 0xE3500000 | t << 16 | n, 0xE2500000 | t << 16 | other << 12 | n, 0xE3100000 | t << 16 | n, 0xE1B00000 | other << 12 | t,
                                   0xE1500000 | t << 16 | other, 0xE2100000 | t << 16 | other << 12 | n)))
                self.w(rng.randrange(14) << 28 | rng.choice((0x3A00000, 0x2800000 | t << 16, 0x2400000 | t << 16, 0x1A00000 | r, 0x3E00000, 0x2600000 | t << 16)) & ~(0xFF if False else 0) | t << 12 | rng.randrange(8))
            self.w(rng.choice((0xE2000007, 0xE1A00000, 0xE0200000 | r, 0xE3C00001, 0xE0800000 | t)) & ~(15 << 16) | (t << 16) | t << 12 | (t if rng.random() < .3 else 0))
            self.w(0xE08FF100 | t, 0xE1A00000)
            for to in self.table_row(16):
                self.branch(to)
        elif k == 29:           # a function that begins late, and never ends
            self.w(0xE59F0000 | r << 12, 0xE12FFF1E if 'THUMB' in self.arch else 0xE1A0F00E)
            self.fixups.append((self.here, self.here + 4, 0))
            self.w(0)
            for _ in range(rng.choice((3, 4, 5, 5, 6))):
                self.w(0xE2800001 | self.reg() << 16 | self.reg() << 12)
            self.w(rng.choice((0xE92D4010, 0xE52DE004)))
            self.w(0xE2800001 | r << 16 | r << 12)
            self.branch(self.here - 4)
        elif k == 30:           # signed bytes and halfwords out of a table, or kept words
            self.w(0xE2000003 | r << 16 | t << 12, 0xE28F0000 | r << 12 | 16)
            self.w(rng.choice((0xE19000D0, 0xE0D000B2, 0xE0C000D0, 0xE1B000F2, 0xE4900004, 0xE5B00004)) | r << 16 | t << 12 if rng.random() < .3 else 0xE19000D0 | r << 16 | t << 12 | t)
            self.w(0xE08FF100 | t)
            self.w(0xE1A00000, 0xE1A00000, *(rng.choice((0x01FF02FE, 0x0203FE01, 0x05040302, 0xFFFE0104)) for _ in range(3)))
            self.ordinary()
        elif k in (31, 32):     # the number goes by way of memory, and its place may change
            b = rng.choice([x for x in range(8) if x not in (r, t)] + [SP])
            self.w(0xE2000007 | r << 16 | t << 12)
            for _ in range(rng.choice((1, 1, 2))):
                self.w(0xE5800004 | b << 16 | t << 12)
            for _ in range(rng.choice((0, 1, 1, 2))):
                self.w(rng.choice((0xE2800004 | b << 16 | b << 12, 0xE2400004 | b << 16 | b << 12, 0xE5900000 | b << 16 | b << 12, 0xE5C00004 | b << 16 | r << 12, 0xE5800004 | b << 16 | r << 12,
                                   0xE1C000B4 | b << 16 | r << 12, 0xE5800008 | b << 16 | r << 12, 0xE5D00004 | b << 16 | t << 12, 0xE2800000 | b << 16 | r << 12, 0xE1A00000 | r << 12 | t)))
            self.w(0xE5900000 | b << 16 | t << 12 | rng.choice((4, 4, 4, 0, 8)))
            self.w(0xE08FF100 | rng.choice((t, t, r)), 0xE1A00000)
            for to in self.table_row(8):
                self.branch(to)
        elif k == 33:           # a table of labels that also names the function behind them: known only once that one is
            self.w(0xE590C004, rng.choice((0xE12FFF1C, 0xE1A0F00C)) if 'THUMB' in self.arch else 0xE1A0F00C)
            labels = []
            for _ in range(rng.choice((3, 4, 5))):
                labels.append(self.here)
                self.w(0xE2800001 | r << 16 | r << 12, 0xE1A0F00E)
            labels.insert(rng.choice((0, len(labels), len(labels))), self.here)
            self.w(0xE92D4010, 0xE2800001, 0xE8BD8010, 0)
            self.fixups += [(self.here + 4 * i, to, 0) for i, to in enumerate(labels)]
            self.w(*[0] * len(labels), 0)
        elif k == 34 and 'THUMB' in self.arch:      # behind a call that never comes back: a function of the other state
            self.w(0xE59F0000 | r << 12 | 16, 0xE92D4010)
            self.branch(self.place(), link=1)
            self.fixups.append((self.here + 12, self.here, 1))
            self.w(rng.choice((0x30012001, 0x1C492001, 0x20012101)), rng.choice((0x47703001, 0x47703101)), rng.choice((0xFFFFFFFF, 0xF7FFFFFF, 0xE1A00000)), 0)
        elif k == 35:           # code that writes beside itself, by constants it has made
            self.w(0xE28F0000 | t << 12 | 4 * rng.randrange(12), rng.choice((0xE5800000, 0xE5A00004, 0xE4800008, 0xE8800006, 0xE9A00006, 0xE8200006, 0xE5C00003)) | t << 16 | (r & 6) << 12)
            self.w(rng.choice((0xE5800000, 0xE5000004, 0xE1C000B6, 0xE1C000F8)) | t << 16 | (r & 6) << 12)
        elif k == 36:           # a table whose address was made long before the switch, and what may have come in between
            t &= 3
            r = r if r != t else 4
            others = [x for x in range(8) if x != t]
            at = self.here
            self.w(0)
            between = 0x07F000F0, 0x07F000F0, 0x17F000F0, 0x37F000F0, 0x07F000F0, 0x07F000F0, 0x012FFF33, 0xE12FFF33, 0x0B000001, 0x03A00000 | t << 12, 0xE7F000F0, 0x01200070
            if rng.random() < .6:
                self.w(rng.choice(between))
            for _ in range(rng.randrange(24, 32)):
                x = rng.choice(others)
                self.w(rng.choice((0xE2800001, 0xE2200001, 0xE2400001)) | x << 16 | x << 12)
            if rng.random() < .3:
                self.w(rng.choice(between))
            self.limit(r, n)
            self.w(0xE790F100 | t << 16 | r)
            self.words[at // 4] = 0xE28F0000 | t << 12 | (self.here - at - 8 >> 2) | 0xF00       # (ADR: the distance is a turned byte)
            self.fixups += [(self.here + 4 * i, self.here + 4 * rng.randrange(n + 1, n + 12), 0) for i in range(n + 1)]
            self.w(*[0] * (n + 1))
        else:
            self.w(rng.getrandbits(32))

    def bytes(self, base):
        out = bytearray(struct.pack(f'<{len(self.words)}I', *self.words))
        for at, to, odd in self.fixups:
            if 0 <= at <= len(out) - 4:
                struct.pack_into('<I', out, at, (base + to & ~1) + odd & 0xFFFFFFFF)
        return out


class Thumb(Arm):
    """Halfwords of Thumb and Thumb-2 code"""
    step = 2

    @property
    def here(self):
        return 2 * len(self.words)

    def w(self, *halves):
        for x in halves:
            self.words.append(x & 0xFFFF)

    def wide(self, x):
        self.w(x >> 16, x)

    def place(self, near=False):
        if near or self.rng.random() < .6:
            return max(0, min(self.size - 2, self.here + 2 * self.rng.randrange(-30, 60)))
        return 2 * self.rng.randrange(self.size // 2)

    def branch(self, to, link=0, cond=14):
        d = to - self.here - 4
        if link or cond == 14 and not -2048 <= d < 2048:
            self.w(0xF000 | d >> 12 & 0x7FF, 0xF800 | d >> 1 & 0x7FF)
        elif cond == 14:
            self.w(0xE000 | d >> 1 & 0x7FF)
        else:
            self.w(0xD000 | cond << 8 | d >> 1 & 0xFF)

    def limit(self, r, n):
        self.w(0x2800 | r << 8 | n)
        if self.rng.random() < .15:
            self.ordinary()
        self.branch(self.here + 2 * self.rng.randrange(4, 60), cond=self.rng.choice((8, 8, 2, 2, 9)))

    def align(self):
        if self.here & 2:
            self.w(self.rng.choice((0, 0x46C0, 0xBF00)))

    def ordinary(self):
        rng, k = self.rng, self.rng.randrange(13)
        a, b, c = self.reg(), self.reg(), self.reg()
        if k < 2:
            self.w(0x4000 | rng.randrange(16) << 6 | b << 3 | a)
        elif k == 2:
            self.w(rng.choice((0x2000, 0x3000, 0x3800, 0x2800)) | a << 8 | rng.randrange(256))
        elif k == 3:
            self.w(0x4800 | a << 8 | rng.randrange(40))
        elif k == 4:
            self.w(0x6000 | rng.randrange(8) << 11 | rng.randrange(32) << 6 | b << 3 | a)
        elif k == 5:
            self.w(0x9000 | a << 8 | (b & 3))
            if rng.random() < .7:
                self.w(0x9800 | c << 8 | (b & 3))
        elif k == 6:
            self.w(0xA000 | a << 8 | rng.randrange(40))
            if rng.random() < .3:
                self.w(rng.choice((0x6000, 0xC000 | a << 8, 0x7000)) | (0 if False else a << 3) | b)
        elif k == 7:
            self.w(rng.choice((0x1C00, 0x1800, 0x0000, 0x4600, 0x0800)) | b << 3 | a)
        elif k == 8:
            self.w(rng.choice((0xB002, 0xB082, 0xDF00, 0xBE00, 0xDE00, 0xBA00, 0xB2C0, 0x46C0)))
        elif k == 9 and 'THUMB2' in self.arch:
            self.wide(rng.choice((0xF04F0000 | a << 8 | 5, 0xF8D00000 | b << 16 | a << 12, 0xE9D00100 | b << 16 | a << 12, 0xF2400000 | a << 8 | c, 0xFB00F000 | b << 16 | a << 8 | c,
                                  0xF3C00000 | b << 16 | a << 8 | c, 0xE8900006 | b << 16, 0xF9200A0F | b << 16, 0xEE000A10 | b << 12, 0xF1000000 | b << 16 | a << 8, 0xF8C00004 | b << 16 | a << 12,
                                  0xE8400000 | b << 16 | a << 12 | c << 8, 0xEF000840 | (b & 6) << 16 | (a & 6) << 12 | c & 6)))
        elif k == 10 and 'THUMB2' in self.arch:        # IT
            self.w(0xBF00 | rng.randrange(14) << 4 | rng.randrange(1, 16))
            for _ in range(rng.randrange(1, 5)):
                self.w(rng.choice((0x2000 | a << 8, 0x4770, 0x1C00 | b << 3 | a, 0x2800 | a << 8, 0x4600 | b << 3 | a, 0xBD10)))
        else:
            self.w(0x1C00 | rng.randrange(8) << 6 | b << 3 | a)

    def bytes_row(self, n, most):
        rows = [self.rng.randrange(n // 2 + 1, n // 2 + most) for _ in range(n)]
        rows += [0] * (n & 1)
        return [rows[i] | rows[i + 1] << 8 for i in range(0, len(rows), 2)]

    def idiom(self):
        rng, k = self.rng, self.rng.randrange(29)
        r, t = rng.sample(range(8), 2)
        n = rng.choice((1, 2, 3, 4, 7, 8, 15))
        two = 'THUMB2' in self.arch
        if k == 0:              # MOV PC, r with a table of addresses behind it
            if rng.random() < .85:
                self.limit(r, n)
            self.w(0x0080 | r << 3 | r)
            if (self.here & 2) == 0:
                self.w(0x46C0)
            self.w(0xA001 | t << 8, 0x5800 | r << 6 | t << 3 | r, rng.choice((0x4687, 0x4687, 0x4700)) | r << 3)
            self.align()
            self.fixups += [(self.here + 4 * i, self.here + 4 * (n + 1) + 2 * rng.randrange(30), rng.random() < .9) for i in range(n + 1)]
            self.w(*[0] * 2 * (n + 1))
        elif k == 1:            # ADD PC, r with halfwords
            if rng.random() < .85:
                self.limit(r, n)
            self.w(0x0040 | r << 3 | r, 0x4478 | r, 0x8880 | r << 3 | r)
            if rng.random() < .3:
                self.w(0x5E00 | r)
            self.w(0x0400 | r << 3 | r, 0x1400 | r << 3 | r, 0x4487 | r << 3)
            self.w(*(2 * rng.randrange(n, n + 30) for _ in range(n + 1)))
        elif k == 2 and two:    # TBB, TBH
            if rng.random() < .8:
                self.limit(r, n)
            wide = rng.random() < .4
            self.wide(0xE8DFF000 | wide << 4 | r)
            self.w(*((rng.randrange(n + 1, n + 30) for _ in range(n + 1)) if wide else self.bytes_row(n + 1, 40)))
        elif k == 3:            # GCC's helper: it reads the table behind its call, and drops LR's low bits
            at = self.here
            self.w(0xB402, 0x4671, 0x0849, 0x0049, 0x5C09, 0x0049, 0x448E, 0xBC02, 0x4770)
            self.limit(0, n)
            self.branch(at, link=1)
            self.w(*self.bytes_row(n + 1, 30))
        elif k == 4:            # libgcc's division: into a row of steps
            self.align()
            steps = rng.choice((4, 31, 32))
            self.w(0xA200 | rng.choice((1, 2)), 0x0103 | 0 if rng.random() < .5 else 0x011B, 0x18D3 if rng.random() < .5 else 0x18D3, 0x469F)
            if two:
                self.words[-3:-1] = [0xEB02, 0x1303]
            for _ in range(steps):
                self.w(0x09C3, 0x428B, 0xD301, 0x01CB, 0x1AC0, 0x4152, 0x46C0, 0x46C0) if not two else self.wide(0xEBB1130 << 4 | 2)
            self.w(0x4770)
        elif k == 5:
            self.w(0xB500 | rng.randrange(256))
        elif k == 6:
            self.w(rng.choice((0xBD10, 0xBD00, 0x4770, 0x4770, 0x46F7)))
        elif k == 7:            # a return by way of a register
            self.w(0xBC00 | 1 << r, 0x4700 | r << 3)
        elif k in (8, 9, 10):
            self.branch(self.place(), link=1)
        elif k in (11, 12):
            to = max(self.here - 200, min(self.place(True), self.here + 200))
            self.branch(to, cond=rng.choice((14, 0, 1, 10, 3)))
        elif k == 13:           # a call, and then something else than code
            self.branch(self.place(), link=1)
            self.w(*rng.choice(((0xFFFF, 0xFFFF), (0,), (0x46C0, 0xE800), (0x4010, 0xE92D), (0x46C0, 0x4010, 0xE92D), (0xBF00, 0xB750))))
        elif k == 14 and 'BLX' in self.arch:
            d = (self.place() & ~3) - (self.here + 4 & ~3)
            self.w(0xF000 | d >> 12 & 0x7FF, 0xE800 | d >> 1 & 0x7FE)
        elif k == 15:           # over into ARM code
            self.align()
            self.w(0x4778, 0x46C0)
            self.w(0xE001 if rng.random() < .3 else 0x000E, 0xEA00)
        elif k == 16:           # a tail call by a literal
            self.w(0x4B00 | rng.randrange(3), 0x4718)
            self.align()
            self.fixups.append((self.here, self.place(), rng.randrange(2)))
            self.w(0, 0)
        elif k == 17:           # labels
            self.align()
            odd = rng.random() < .3
            for _ in range(rng.randrange(4, 9)):
                self.fixups.append((self.here, self.here + 2 * rng.randrange(-60, 100), odd if rng.random() < .95 else not odd))
                self.w(0, 0)
        elif k == 18:
            self.w(*[rng.choice((0, 0x46C0, 0xBF00))] * rng.randrange(1, 7))
        elif k == 19:           # masked: no comparison
            self.w(0x2000 | t << 8 | n, 0x4000 | t << 3 | r, 0x0080 | r << 3 | r)
            self.align()
            self.w(0xA001 | t << 8, 0x5800 | r << 6 | t << 3 | r, 0x4687 | r << 3, 0x46C0)
            self.fixups += [(self.here + 4 * i, self.here + 4 * (n + 1) + 2 * rng.randrange(30), 1) for i in range(n + 1)]
            self.w(*[0] * 2 * (n + 1))
        elif k == 20:           # the end of a frame reached by BL
            at = self.here
            if rng.random() < .5:
                self.w(0xB001 | rng.randrange(4), rng.choice((0xBDF0, 0xBC10)), 0xBC02, 0x4708)
            else:               # (the register is anybody's after the call, or not)
                self.w(0xBC00 | 1 << r)
                self.branch(self.place(), link=1)
                self.w(rng.choice((0xB001, 0x1C00, 0xB081)), 0x4700 | r << 3)
            if rng.random() < .7:
                self.w(0xB510)
                self.branch(at, link=1)
                self.w(0xBD10)
        elif k == 21 and two:
            self.w(0xB100 | rng.randrange(2) << 11 | rng.randrange(32) << 3 | r)
        elif k == 22 and two:   # a comparison by IT, a table at a known place
            self.w(0x2800 | r << 8 | n, 0xBF88)
            self.branch(self.here + 60)
            self.wide(0xE8DFF000 | r)
            self.w(*self.bytes_row(n + 1, 40))
        elif k == 23:
            self.w(0x46FE, 0x4700 | r << 3)
        elif k == 24 and two:   # LDR PC with a table
            self.limit(r, n)
            self.align()
            self.wide(0xF20F0000 | t << 8 | 8)
            self.wide(0xF850F020 | t << 16 | r)
            self.fixups += [(self.here + 4 * i, self.here + 4 * (n + 1) + 2 * rng.randrange(30), 1) for i in range(n + 1)]
            self.w(*[0] * 2 * (n + 1))
        elif k == 25 and two:
            self.wide(rng.choice((0xF8BDF010 | 0, 0xE8BD8010, 0xE92D4010, 0xF85DFB04, 0xF0009000 | rng.randrange(0x7FF), 0xF0008000 | rng.randrange(0x7FF), 0xF7F0A000)))
        elif k == 27:           # a function that begins late, and never ends
            self.align()
            self.w(0x4800 | r << 8, 0x4770)
            self.fixups.append((self.here, self.here + 4, 1))
            self.w(0, 0)
            for _ in range(rng.choice((3, 4, 5, 5, 6))):
                self.w(0x3001 | self.reg() << 8)
            self.w(0xB500 | 1 << r, 0x3001 | r << 8, 0xE7FD)
        else:
            self.w(rng.getrandbits(16))

    def bytes(self, base):
        out = bytearray(struct.pack(f'<{len(self.words)}H', *self.words))
        for at, to, odd in self.fixups:
            if 0 <= at <= len(out) - 4:
                struct.pack_into('<I', out, at, (base + to & ~1) + bool(odd) & 0xFFFFFFFF)
        return out


def code_of(rng, arch, base, size, thumb):
    out = (Thumb if thumb else Arm)(rng, size, arch)
    while out.here < size:
        if rng.random() < .55:
            out.ordinary()
        else:
            out.idiom()
    return out.bytes(base)[:size]


def exception_tables(rng, base, code_base, code_size, thumb):
    """.ARM.extab and .ARM.exidx for some places in the code -> bytes, for address `base`"""
    prel = lambda to, at: to - at & 0x7FFFFFFF
    rows = sorted({code_base + 4 * rng.randrange(code_size // 4) for _ in range(rng.choice((2, 4, 5, 9)))})
    if rng.random() < .25 and code_size >= 256:         # a list, and right behind it rows that end nowhere, with another list among them
        rows = sorted({code_base + 4 * rng.randrange(code_size // 4) for _ in range(24)})
        k, out = rng.randrange(4, 12), bytearray()
        for a in rows[:k]:
            out += struct.pack('<2I', prel(a, base + len(out)), 0x80B0B0B0 if a != rows[k - 1] else 1)
        for a in rows[k:]:
            out += struct.pack('<I', prel(a, base + len(out)))
        return bytes(out + struct.pack('<I', 1))
    extab, where = bytearray(), {}
    for a in rows:
        if rng.random() < .6:
            where[a] = base + len(extab)
            extab += struct.pack('<I', prel(code_base + rng.randrange(2), base + len(extab)))
            extab += struct.pack('<I', rng.choice((0, 0, 1)) << 24)
            extab += bytes(4 * (extab[-1]))
            sites = bytearray()
            for _ in range(rng.randrange(1, 4)):
                pad = rng.choice((0, 4 * rng.randrange(1, 40), 4 * rng.randrange(1, 40) + 1, 200, 5000))
                for v in (4, 4, pad, 1):
                    while v > 127:
                        sites.append(v & 127 | 128)
                        v >>= 7
                    sites.append(v)
            extab += bytes([rng.choice((255, 255, 255, 0)), rng.choice((255, 255, 0)), 1, len(sites)]) if rng.random() < .9 else b'\xff\x00\x81\x00'
            extab += sites
            extab += bytes(-len(extab) % 4)
    out = extab
    for a in rows:
        at = base + len(out)
        second = prel(where[a], at + 4) if a in where else rng.choice((1, 0x80B0B0B0, 0x80B0B0B0))
        out += struct.pack('<2I', prel(a, at), second)
    if rng.random() < .85:
        out += struct.pack('<2I', prel(code_base + code_size, base + len(out)), 1)
    if rng.random() < .3:
        out += bytes(8 * rng.randrange(6))
    return bytes(out)


def spoil(rng, data, times):
    """Faults: bits turned over, pieces cleared, copied elsewhere"""
    data = bytearray(data)
    for _ in range(times):
        if len(data) < 16:
            break
        at = rng.randrange(len(data) - 8)
        k = rng.randrange(5)
        if k < 2:
            data[at] ^= 1 << rng.randrange(8)
        elif k == 2:
            at &= ~1
            n = 2 * rng.randrange(1, 9)
            data[at:at + n] = bytes(len(data[at:at + n]))
        elif k == 3:
            n, to = 4 * rng.randrange(1, 9), rng.randrange(len(data)) & ~3
            piece = data[at & ~3:(at & ~3) + n][:len(data) - to]
            data[to:to + len(piece)] = piece
        else:
            struct.pack_into('<I', data, at & ~3, rng.choice((0xE12FFF1E, 0x4770B510, 0xE92D4010, 0xEBFFFFFE, 0xE08FF100, 0x46874687, 0xF7FFFFFE)))
    return bytes(data)


def pointers(rng, count, places):
    out = b''
    for _ in range(count):
        out += struct.pack('<I', rng.choice(places) + rng.choice((0, 0, 0, 1, 1, 1, 2, 3)) if rng.random() < .8 else rng.getrandbits(32))
    return out


def program(rng, compiled, mixed=.3):
    """mixed: how often it is one of instructions of every kind -> (arch name, Image's arguments, entries, options)"""
    if compiled and rng.random() < .1:                     # a compiled one, spoiled
        name, entry, segments = rng.choice(compiled)
        arch = rng.choice([a for a in ('v4t', 'v5te', 'v6k', 'v7a') if a in name] or ('v6k', 'v6k', 'v7a', 'v5te'))
        segments = [(a, spoil(rng, d, rng.choice((0, 1, 5, 20))) if c else d, c, k) for a, d, c, k in segments]
        entries = [(entry & ~1, bool(entry & 1))]
        places = [a + (rng.randrange(len(d)) & ~1) for a, d, c, _ in segments if c for _ in range(20)]
    elif rng.random() < mixed:                              # instructions of every kind
        arch = rng.choice(('v4t', 'v5te', 'v6k', 'v6k', 'v7a', 'v7a', 'v7a+div'))
        features = isa.V7A | {'DIV'} if arch == 'v7a+div' else isa.ARCHES[arch]
        base, thumb = rng.choice((0x100000, 0x100002, 0xFFFF0000)), rng.random() < .6
        base &= ~1 if thumb else ~3
        segments = [(base, every_kind(rng, features, rng.choice((40, 400, 1500)), thumb), True, True)]
        entries = [(base, thumb)]
        places = [base + (rng.randrange(len(segments[0][1])) & ~3) for _ in range(20)]
    else:
        arch = rng.choice(('v4', 'v4t', 'v4t', 'v5te', 'v6k', 'v6k', 'v7a', 'v7a'))
        both, size, base = 'THUMB' in isa.ARCHES[arch], rng.choice((64, 256, 256, 500, 500, 1024, 1024, 1024, 5000)) & ~3, rng.choice((0x100000, 0x8000000, 0, 0xFFF00000))
        first = both and rng.random() < .5
        data = code_of(rng, isa.ARCHES[arch], base, size, first)
        states = [(base, size, first)]
        if both and rng.random() < .5:                      # the other state behind it
            more = rng.choice((200, 200, 600)) & ~3
            data += code_of(rng, isa.ARCHES[arch], base + size, more, not first)
            states.append((base + size, more, not first))
        data = spoil(rng, data, rng.choice((0, 0, 0, 2, 9)))
        if rng.random() < .1:
            data = data[:rng.randrange(len(data))]
        writable = rng.random() < .15
        segments = [(base, data, True, not writable)]
        places = [b + (rng.randrange(n) & ~(1 if t else 3)) for b, n, t in states for _ in range(20)]
        entries = [(base, first)] + [(b + (rng.randrange(n) & ~(1 if t else 3)), t) for b, n, t in states for _ in range(rng.choice((0, 1, 3)))]
        at = base + len(data) + 3 & ~3
        if rng.random() < .5 and at < 0xFFFFF000:
            segments.append((at + 0x100, exception_tables(rng, at + 0x100, base, max(4, len(data)), first), rng.random() < .1, True))
            at += 0x100 + len(segments[-1][1]) + 0x40
        if rng.random() < .7 and at < 0xFFFFF000:
            segments.append((at + rng.randrange(4), pointers(rng, rng.randrange(1, 40), places), False, rng.random() < .3))
        if rng.random() < .05:
            entries[0] = entries[0][0] + 2, entries[0][1]
    patched = [a + (rng.randrange(len(d) + 1) & ~3) for a, d, _, _ in segments if d for _ in range(rng.choice((0, 0, 0, 5)))]
    options = {}
    if rng.random() < .3:
        options['pointers'] = False
    if rng.random() < .2:
        options['gaps'] = False
    if rng.random() < .3:
        options['hints'] = [rng.choice(places) + rng.choice((0, 1, 1, 0, 2)) for _ in range(rng.randrange(12))]
    return arch, (segments, patched), entries, options


def image_of(made):
    segments, patched = made
    return flow.Image([flow.Segment(a, d, code=c, constant=k) for a, d, c, k in segments], patched)


if __name__ == '__main__':
    print(__doc__)
