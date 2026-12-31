#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""test_same_superh.py - do tools/blood/superh and the Python lifters for the Dreamcast and the Saturn find the same
functions and write the same C?

  python test_same_superh.py <RecompArch folder> <recomparch-lift program> [--rounds 200] [--seed 1] [--program FILE ...]
  python test_same_superh.py --help

First whether superh/tables.blood is up to date, then every instruction with random operands, alone and in the delay slot
of every branch. Each round makes a random program full of what the finder looks for (literal pools, known and unknown
calls, switches of every shape at the limits of their rules, shared endings, tables of functions, code that runs into data
or off the end, odd addresses) for each console, and spoils a job file. --program: also programs, ELF files or plain code
for the Dreamcast (the ones in tools/dreamcast_test are always done). Stops at the first difference and prints it.
"""
import argparse
import contextlib
import functools
import io
import os
import random
import struct
import subprocess
import sys
import tempfile
import time

ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument('repo')
ap.add_argument('exe')
ap.add_argument('--rounds', type=int, default=200)
ap.add_argument('--seed', type=int, default=1)
ap.add_argument('--program', action='append', default=[])
o = ap.parse_args()
REPO, EXE = os.path.abspath(o.repo), os.path.abspath(o.exe)
sys.path[:0] = [os.path.join(REPO, 'tools'), os.path.join(REPO, 'tools', 'blood', 'superh')]
os.environ['RECOMP_BLOOD_EXE'], os.environ['RECOMP_BLOOD'] = EXE, '1'
import blood_run                                    # noqa: E402
import blood_superh                                 # noqa: E402
import gen_tables                                   # noqa: E402
import saturn_sh2                                   # noqa: E402
from dreamcast import program as dreamcast          # noqa: E402
from superh import cgen, flow, isa                  # noqa: E402

with open(os.path.join(REPO, 'tools', 'blood', 'superh', 'tables.blood'), encoding='utf-8') as f:
    if f.read() != gen_tables.generate(isa, cgen, saturn_sh2):
        sys.exit('tables.blood is out of date: run tools/blood/superh/gen_tables.py')

# The reference answers the same question about a word again and again; here it may remember (that alone makes it twice as fast)
_registers, _to_c = isa.registers, cgen.to_c
isa.decode = functools.lru_cache(None)(isa.decode)
_known = functools.lru_cache(None)(lambda op, arch: _registers(isa.decode(op, arch)))
isa.registers = lambda insn: _known(insn.op, insn.arch)
_text = functools.lru_cache(200000)(lambda code, arch, values: _to_c(code, arch, dict(values)))
cgen.to_c = lambda code, arch, values: _text(code, arch, tuple(values.items()))

ROWS = {a: {r.name: r for r in isa.ROWS if a in r.archs} for a in isa.ARCHS}
SEQ = {a: [r for r in ROWS[a].values() if r.flow == isa.SEQ and 'sr' not in r.flags] for a in isa.ARCHS}
RTS, NOP, SLEEP, TRAPA, LDC_SR = 0x000B, 0x0009, 0x001B, 0xC320, 0x400E
started = {}        # command -> its last job
_start = blood_run.start


def start(what, data):
    started[what] = data
    return _start(what, data)


blood_run.start = start


def word_of(rng, row):
    return row.value | rng.getrandbits(16) & ~row.mask & 0xFFFF


class Maker:
    """One random program: code with its literal pools, tables and pointers."""

    def __init__(self, rng, arch, base, size):
        self.rng, self.arch, self.base, self.size = rng, arch, base, size
        self.order = 'little' if arch == isa.SH4 else 'big'
        self.data, self.starts, self.holes = bytearray(), [], []
        while len(self.data) < size:
            rng.choice((self.function, self.function, self.function, self.function, self.switch, self.switch, self.pointers, self.junk, self.shared,
                        self.two_limits, self.table_first))()
        if rng.random() < .5:
            self.finish()
        for at in self.holes:       # (now that all functions are known)
            self.long_at(at, self.somewhere())

    @property
    def pc(self):
        return self.base + len(self.data)

    def words(self, *values):
        for w in values:
            self.data += (w & 0xFFFF).to_bytes(2, self.order)

    def long_at(self, at, value):
        self.data[at:at + 4] = (value & 0xFFFFFFFF).to_bytes(4, self.order)

    def long(self, value):
        self.data += (value & 0xFFFFFFFF).to_bytes(4, self.order)

    def somewhere(self):
        """An address: mostly of a function."""
        rng = self.rng
        k = rng.randrange(20)
        if k < 13 and self.starts:
            return rng.choice(self.starts)
        inside = self.base + 2 * rng.randrange(max(1, self.size // 2))
        return {13: inside + 1, 14: self.base + self.size + rng.choice((-4, -2, 0, 2)), 15: rng.getrandbits(32), 16: 0, 17: 0xFFFFFFFE}.get(k, inside)

    def one(self):
        """A quiet instruction."""
        rng = self.rng
        while True:
            w = word_of(rng, rng.choice(SEQ[self.arch])) if rng.random() < .97 else rng.getrandbits(16)
            insn = isa.decode(w, self.arch)
            if insn is not None and insn.row.flow == isa.SEQ and ('sr' not in insn.row.flags or rng.random() < .3):
                return w

    def some(self, *counts):
        self.words(*[self.one() for _ in range(self.rng.choice(counts))])

    def slot(self):
        rng = self.rng
        k = rng.randrange(24)
        return {0: rng.getrandbits(16), 1: RTS, 2: 0x0000, 3: SLEEP, 4: TRAPA, 5: 0xC700 | rng.randrange(8), 6: 0xD000 | rng.randrange(4096),
                7: LDC_SR, 8: 0x9000 | rng.randrange(4096), 9: 0x8900}.get(k, NOP if k < 14 else self.one())

    def align(self):
        if len(self.data) % 4:
            self.words(NOP)

    def branch(self):
        """A branch within the function or to anywhere."""
        rng = self.rng
        k, near = rng.randrange(6), rng.choice((-20, -9, -4, -3, -2, -1, 0, 1, 2, 3, 5, 9, 30))
        if k < 4:
            self.words((0x8900, 0x8B00, 0x8D00, 0x8F00)[k] | near & 0xFF)
            if k > 1:
                self.words(self.slot())
            return
        far = (self.somewhere() - self.pc - 4) // 2 if rng.random() < .5 else near
        self.words((0xA000 if k == 4 else 0xB000) | far & 0xFFF, self.slot())

    def reg(self):
        return self.rng.choice((0, 1, 2, 3, 7, 8, 9, 14, 15))

    def constant(self, r, value, pool):
        """Makes a register hold a value; pool gets (place, value)."""
        rng = self.rng
        k = rng.randrange(8)
        if k == 0:
            value = isa.sign(value & 0xFFFF, 16)
            pool.append((len(self.data), value, 2))
            self.words(0x9000 | r << 8)
        elif k == 1:        # through another register, with something added
            add = rng.randrange(-128, 128)
            pool.append((len(self.data), value - add, 4))
            other = self.reg()
            self.words(0xD000 | other << 8, 0x7000 | other << 8 | add & 0xFF, 0x6003 | r << 8 | other << 4)
        else:
            pool.append((len(self.data), value, 4))
            self.words(0xD000 | r << 8)

    def flush(self, pool):
        """The literal pool; a constant that is out of reach stays whatever it is."""
        self.align()
        for at, value, size in pool:
            here = self.base + at
            if size == 4 and self.pc % 4 == 2:
                self.words(NOP)
            d = (self.pc - (here + 4 & ~3)) // 4 if size == 4 else (self.pc - here - 4) // 2
            if 0 <= d < 256:
                w = int.from_bytes(self.data[at:at + 2], self.order)
                self.data[at:at + 2] = (w | d).to_bytes(2, self.order)
            if size == 4:
                self.long(value)
            else:
                self.words(value)

    def begin(self):
        if self.rng.random() < .93 and len(self.data) % 2:
            self.data.append(9)
        self.starts.append(self.pc)

    def end(self):
        rng = self.rng
        k = rng.randrange(16)
        if k == 0:
            self.words(0xA000 | (self.somewhere() - self.pc - 4) // 2 & 0xFFF, self.slot())
        elif k == 1:
            self.words(0x402B | self.reg() << 8, self.slot())       # an unknown jump
        elif k == 2:
            self.words(0x002B, self.slot())
        elif k > 3:                                                 # (3: it runs into whatever comes)
            self.words(RTS, self.slot())

    def function(self):
        rng = self.rng
        self.begin()
        pool = []
        for _ in range(rng.choice((0, 1, 2, 4, 8))):
            self.some(0, 1, 3, 6)
            k = rng.randrange(12)
            if k < 5:
                self.branch()
            elif k < 9:             # through a register: calls, and jumps to known places
                r = self.reg()
                relative = rng.random() < .3
                target = self.somewhere()
                way = rng.choice((0x400B, 0x400B, 0x402B)) if not relative else rng.choice((0x0003, 0x0003, 0x0023))
                if way in (0x402B, 0x0023) and rng.random() < .6:   # at the limits of "inside this function"
                    target = self.starts[-1] + rng.choice((0, 2, 20, 0xFFFE, 0x10000, -2))
                if relative:
                    target -= self.pc + 8
                self.constant(r, target, pool)
                if rng.random() < .3:
                    self.some(0, 1, 2)
                if rng.random() < .1:       # it may be another one on some way
                    self.words(0x8900)
                    self.constant(r, self.somewhere(), pool)
                self.words(way | r << 8, self.slot())
                if way in (0x402B, 0x0023):
                    break
            elif k == 9:
                self.words(rng.choice((TRAPA, SLEEP, LDC_SR | self.reg() << 8, 0x4007 | self.reg() << 8)))
            elif k == 10 and rng.random() < .3:
                self.words(rng.getrandbits(16))
        self.end()
        if pool and rng.random() < .95:
            self.flush(pool)

    def switch(self):
        """A jump through a table: every shape compilers write, any part of it perhaps missing or odd."""
        rng = self.rng
        self.begin()
        pool, index, base = [], rng.choice((0, 0, 1, 4, 8)), rng.choice((1, 2, 3, 9))
        n, size = rng.choice((1, 2, 3, 4, 7, 12)), rng.choice((1, 2, 2, 4))
        self.some(0, 0, 2)
        limited = rng.random() < .75
        out_at = None
        if limited:
            r = 7 if index != 7 else 6
            count = n - 1 + rng.choice((0, 0, 0, 0, 1, 1, -1, 2000))
            hi = rng.random() < .6
            if 0 <= count < 128 and rng.random() < .8:
                self.words(0xE000 | r << 8 | count)
            else:
                self.constant(r, count, pool)
            self.words((0x3006 if hi else 0x3002) | index << 8 | r << 4)
            out_at = len(self.data)
            self.words(0x8900, *([self.one()] * rng.choice((0, 0, 0, 1))))
        relative = rng.random() < .7            # braf: from the jump; else jmp to whole addresses
        if not relative and size < 4:
            relative = rng.random() < .8
        scale = rng.choice((0, 0, 1, 2)) if size < 4 else 0
        way = rng.randrange(4)
        plus = rng.choice((None, None, None, 0, 4, -4))
        target = rng.choice((0, 1, base))
        table = []
        if size > 1:
            self.words((0x4008 if size == 4 else 0x4000) | index << 8 if rng.random() < .9 else 0x3000 | index << 8 | index << 4 | 0xC)
        if way == 0 or index == 0:              # the table's address from mova or a constant, the number in another register
            if index == 0:
                self.words(0x6003 | (4 << 8) | (0 << 4))
                index = 4
            table.append(('mova', len(self.data)))
            self.words(0xC700)
            self.words((0x000C | {1: 0, 2: 1, 4: 2}[size]) | target << 8 | index << 4)
        elif way == 1:                          # R0 + a constant
            self.words(0x6003 | index << 4)
            table.append(('pool', len(self.data)))
            pool.append((len(self.data), None, 4))
            self.words(0xD000 | base << 8)
            self.words((0x000C | {1: 0, 2: 1, 4: 2}[size]) | target << 8 | base << 4)
        else:                                   # added up, then loaded
            table.append(('pool', len(self.data)))
            pool.append((len(self.data), None, 4))
            self.words(0xD000 | base << 8)
            if base == index:
                index = 5
            a, b = (base, index) if rng.random() < .5 else (index, base)
            self.words(0x300C | a << 8 | b << 4)
            self.words((0x6000 | {1: 0, 2: 1, 4: 2}[size]) | target << 8 | a << 4)
        unsigned = size < 4 and rng.random() < .3
        if unsigned:
            self.words((0x600C if (size == 1) == (rng.random() < .95) else 0x600D) | target << 8 | target << 4)
        for _ in range(scale):
            self.words(0x4000 | target << 8 if rng.random() < .7 else 0x300C | target << 8 | target << 4)
        if scale == 2 and rng.random() < .3:
            self.words(0x4008 | target << 8)
            scale += 2
        if plus is not None:
            other = 6 if target != 6 else 5
            self.words(0xE000 | other << 8 | plus & 0xFF)
            if rng.random() < .6:
                self.words(0x300C | target << 8 | other << 4)
            else:
                self.words(0x300C | other << 8 | target << 4)
                if rng.random() < .7:                   # (the sum is what is jumped to)
                    target = other
            if rng.random() < .5:                       # (shifted after the sum: no table any more)
                self.words(0x4000 | target << 8 if rng.random() < .5 else 0x300C | target << 8 | target << 4)
        self.some(0, 0, 0, 1)
        jump = self.pc
        origin = jump + 4 if relative else 0
        self.words((0x0023 if relative else 0x402B) | target << 8, self.slot())
        self.align()
        if rng.random() < .1:
            self.words(NOP, NOP)
        self.flush([p for p in pool if p[1] is not None])
        base_at = self.pc
        for kind, at in table:                  # now the table's address is known
            if kind == 'mova':
                d = (base_at - (self.base + at + 4 & ~3)) // 4
                self.data[at:at + 2] = (0xC700 | d & 0xFF).to_bytes(2, self.order)
        room = len(self.data)
        self.data += bytes(n * size + (n * size) % 2)
        self.flush([(at, base_at, size_) for at, value, size_ in pool if value is None])
        cases, value = [], (plus or 0) + origin
        for _ in range(n):
            if len(self.data) % 2:
                self.data.append(0)
            cases.append(self.pc)
            self.some(0, 1, 3)
            if rng.random() < .8:
                self.end()
        if out_at is not None:
            self.data[out_at:out_at + 2] = (0x8900 | (self.pc - self.base - out_at - 4) // 2 & 0xFF).to_bytes(2, self.order)
        self.words(RTS, NOP)
        if rng.random() < .1:
            cases[rng.randrange(n)] = rng.choice((base_at, base_at + 2, self.base, self.starts[-1], self.pc + 1, self.base + self.size + 4))
        for k, t in enumerate(cases):
            v = t - value >> scale
            self.data[room + k * size:room + (k + 1) * size] = (v & (1 << 8 * size) - 1).to_bytes(size, self.order)

    def cases(self, room, n, value):
        """Fills in a table of words at `room` for n small cases, which follow."""
        for k in range(n):
            self.data[room + 2 * k:room + 2 * k + 2] = (self.pc - value & 0xFFFF).to_bytes(2, self.order)
            self.words(self.one(), RTS, NOP)

    def two_limits(self):
        """Two ways to one switch, which may know different numbers of cases."""
        rng = self.rng
        n = rng.choice((2, 3))
        a, b = n - 1 + rng.choice((-1, 0, 0, 1)), n - 1 + rng.choice((-1, 0, 0, 1, 2))
        self.align()
        self.begin()
        # tst; bt second; mov #a,r7; cmp/hi r7,r1; bra join; nop; second: mov #b,r7; cmp/hi r7,r1; bra join; nop; join: a table of words
        self.words(0x2228, 0x8903, 0xE700 | a, 0x3176, 0xA004, NOP, 0xE700 | b, 0x3176 if rng.random() < .8 else NOP, 0xA000, NOP)
        self.words(0x311C, 0xC702, 0x051D, 0x0523, NOP, NOP)
        origin = self.pc - 2
        room = len(self.data)
        self.data += bytes(2 * n)
        self.cases(room, n, origin)

    def table_first(self):
        """A switch whose table lies in front of its function."""
        self.align()
        table, room, n = self.pc, len(self.data), self.rng.choice((2, 4))
        self.data += bytes(2 * n)
        self.begin()
        at = len(self.data)
        self.words(0xD200, 0x311C, 0x6013, 0x052D, 0x0523, NOP)
        self.cases(room, n, self.pc)
        self.flush([(at, table, 4)])

    def finish(self):
        """The program's last bytes: a constant at the limit of the program, or a branch without its slot."""
        rng = self.rng
        if rng.random() < .5:
            self.align()
            self.long(self.pc + 4)
            self.words(0xD000 | rng.choice((1, 2)) if rng.random() < .7 else 0x9000 | rng.choice((1, 2, 3)), RTS, NOP)
            self.words(*[NOP] * rng.choice((1, 2, 3, 4)))
        else:
            self.align()
            self.long(self.pc + 4)
            self.starts.append(self.pc)
            self.words(self.one(), rng.choice((RTS, 0x8D01, 0xA001, 0x410B)))

    def shared(self):
        """Two functions with one ending, and a branch back to it."""
        self.begin()
        self.some(0, 2)
        self.words(0xA000 | self.rng.choice((2, 3, 4)), NOP)
        self.begin()
        self.some(1, 2, 4)
        self.words(RTS, NOP)
        self.begin()
        self.some(1, 3)
        self.words(0x8900 | -self.rng.randrange(3, 9) & 0xFF, 0xAFF0 | self.rng.randrange(16), NOP)

    def pointers(self):
        self.align()
        for _ in range(self.rng.choice((1, 3, 6))):
            self.holes.append(len(self.data))
            self.long(0)

    def junk(self):
        k = self.rng.randrange(3)
        if k == 0:
            self.data += self.rng.randbytes(self.rng.randrange(1, 40))
        elif k == 1:
            self.words(*[self.one() for _ in range(self.rng.randrange(1, 12))])
        else:
            self.data += bytes(self.rng.choice((2, 4, 16)))


def many_pointers(rng, arch, base):
    """One long piece of code with pointers into all of it: more than pointers() lets through."""
    m = Maker(rng, arch, base, 0)
    m.starts.append(m.pc)
    m.words(RTS, NOP)
    body = m.pc
    n = 2200
    m.words(*[NOP if k % 50 else 0x8901 for k in range(n)], RTS, NOP)
    m.align()
    for k in range(3):
        m.long(m.pc + 12 + 4 * k)       # (functions behind it that no other code runs into)
    for k in range(3):
        m.words(RTS, NOP)
    for _ in range(60):
        m.long(body + 2 * rng.randrange(n // 4))
    return bytes(m.data)


totals = dict.fromkeys(('programs', 'functions', 'switches', 'cases', 'unknown', 'tail jumps', 'calls', 'blocks'), 0)
times = {'Python finds': 0.0, 'Python writes': 0.0, 'Blood finds': 0.0, 'Blood writes': 0.0}


@contextlib.contextmanager
def timed(what):
    t = time.perf_counter()
    yield
    times[what] += time.perf_counter() - t


def fail(what, e):
    sys.exit(f'{what}: {e}')


def same(what, compare, *args):
    try:
        compare(*args)
    except SystemExit as e:
        fail(what, e)


def count(functions):
    totals['programs'] += 1
    totals['functions'] += len(functions)
    for f in functions.values():
        totals['switches'] += len(f.switches)
        totals['cases'] += sum(map(len, f.switches.values()))
        for name, value in (('unknown', f.unknown), ('tail jumps', f.tail_jumps), ('calls', f.calls), ('blocks', f.blocks)):
            totals[name] += len(value)


def compare_dreamcast(data, base, entries, part_bytes, what, library=False):
    image = dreamcast.Image(data, base)
    entries = {a for a in entries if image.base <= a < image.end and not a & 1}
    with timed('Python finds'):
        want = dreamcast._search(image, set(entries))
    with timed('Blood finds'):
        got = blood_superh.find(image, [(base, data)], entries)
    if got is None:
        fail(what, 'Blood found nothing')
    if flow.coverage(want, base, image.end) != flow.coverage(got, base, image.end):
        fail(what, 'coverage differs')
    inside = lambda found: {a: f for a, f in found.items() if image.base <= f.first and f.end <= image.end}
    fresh = inside(got)
    write_dreamcast(image, inside(want), fresh, part_bytes, what)
    same(what, blood_superh.same_functions, want, got)
    count(want)
    return want


def write_dreamcast(image, want, functions, part_bytes, what):
    dreamcast.PART_BYTES = part_bytes
    with timed('Python writes'):
        a = dreamcast._parts(image, want)
    with timed('Blood writes'):
        b = blood_superh.dreamcast(image, functions, part_bytes)
    if b is None:
        fail(what, 'Blood wrote nothing')
    same(what, blood_superh.same_texts, [t for _, t in a], [t for _, t in b], 'part')
    if [n for n, _ in a] != [n for n, _ in b]:
        fail(what, 'the parts differ in size')


def compare_saturn(parts, entries, what):
    image = saturn_sh2.Image(parts, [])
    with timed('Python finds'):
        want = saturn_sh2._search(image, set(entries))
    with timed('Blood finds'):
        got = blood_superh.find(image, parts, entries)
    if got is None:
        fail(what, 'Blood found nothing')
    write_saturn(image, want, got, what)
    same(what, blood_superh.same_functions, want, got)
    count(want)


def whole(p):
    return f'{len(p.order)} {p.row()}\n{p.emit()}{p.table()}'


def write_saturn(image, want, functions, what):
    with timed('Python writes'):
        a = [whole(p) for p in saturn_sh2.pieces(image, want)]
    with timed('Blood writes'):
        b = blood_superh.saturn(image, functions)
        if b is None:
            fail(what, 'Blood wrote nothing')
        b = [whole(p) for p in b]
    same(what, blood_superh.same_texts, a, b, 'function')


def catalogue(rng, arch):
    """Every instruction in a straight line, and in the slot of every delayed branch, as functions made by hand."""
    words, blocks = [], []
    every = [None if r is None else word_of(rng, r) for r in [None] + list(ROWS[arch].values()) * 2]
    every += [r.value for r in ROWS[arch].values()] + [r.value | ~r.mask & 0xFFFF for r in ROWS[arch].values()]
    illegal = next(w for w in iter(lambda: rng.getrandbits(16), None) if isa.table(arch)[w] is None)
    every[0] = illegal
    for w in every:
        row = isa.table(arch)[w]
        if row is None or row.flow != isa.SEQ:
            blocks.append([w] if row is None or not row.delayed else [w, NOP])
        elif not blocks or len(blocks[-1]) > 12 or isa.table(arch)[blocks[-1][-1]] is None or any(isa.table(arch)[x].flow != isa.SEQ for x in blocks[-1]):
            blocks.append([w])
        else:
            blocks[-1].append(w)
    delayed = [r for r in ROWS[arch].values() if r.delayed]
    for w in every:
        for r in rng.sample(delayed, 3):
            blocks.append([word_of(rng, r), w])
    base = 0x8C010000 if arch == isa.SH4 else 0x06004000
    functions, f = {}, None
    for b in blocks:
        at = base + 2 * len(words)
        if f is None or len(f.blocks) > 9 or rng.random() < .1:
            f = functions[at] = flow.Function(at, arch)
        insns = [(at + 2 * k, isa.decode(w, arch)) for k, w in enumerate(b)]
        f.blocks[at] = flow.Block(at, at + 2 * len(b), insns, b)
        words += b
        f.end = base + 2 * len(words)
        if rng.random() < .2:       # some have a table
            f.switches[at + 2 * (len(b) - 2)] = [at]
        if rng.random() < .3:
            words.append(NOP)
    words += [NOP, NOP]
    data = b''.join(w.to_bytes(2, 'little' if arch == isa.SH4 else 'big') for w in words)
    if arch == isa.SH4:
        write_dreamcast(dreamcast.Image(data, base), functions, functions, 4096, 'every instruction')
    else:
        write_saturn(saturn_sh2.Image([(base, data)], []), functions, functions, 'every instruction')
    return len(every)


def spoil(rng, folder):
    """A cut off or changed job is refused, or done like any other: never a hang, and no result with an error."""
    what = rng.choice(sorted(started))
    data = bytearray(started[what])
    cut = rng.random() < .6
    if cut:
        del data[rng.randrange(len(data) // 4) * 4 + rng.choice((0, 0, 1, 2, 3)):]
    else:
        for _ in range(rng.choice((1, 3))):
            at = rng.choice((rng.randrange(min(len(data), 64)), rng.randrange(len(data))))
            data[at] = rng.choice((0, 0xFF, 0x80, rng.randrange(256)))
    job, result = os.path.join(folder, 'job'), os.path.join(folder, 'result')
    with open(job, 'wb') as f:
        f.write(data)
    if os.path.exists(result):
        os.remove(result)
    run = subprocess.run([EXE, what, job, result], capture_output=True, timeout=120)
    if (run.returncode == 0) != os.path.exists(result) or cut and run.returncode == 0:
        sys.exit(f'a spoiled job for {what}: exit code {run.returncode}, a result: {os.path.exists(result)}')
    return run.returncode != 0


def cut_results(rng, image, parts, entries):
    """A cut off or lengthened result is not used."""
    whole_result = _start('sh-find', started['sh-find'])
    for data in (whole_result[:rng.randrange(len(whole_result))], whole_result + bytes(4), b'', bytes(8)):
        blood_run.start = lambda what, job: data
        with contextlib.redirect_stderr(io.StringIO()):
            if blood_superh.find(image, parts, entries) is not None:
                sys.exit('a damaged result was used')
    blood_run.start = start


instructions = sum(catalogue(random.Random(o.seed + k), arch) for k in range(1 + o.rounds // 60) for arch in isa.ARCHS)
print(f'every instruction: {instructions:,} the same, and as many in delay slots')
refused = 0
with tempfile.TemporaryDirectory() as temp:
    for k in range(o.rounds):
        rng = random.Random(o.seed + k)
        what = f'seed {o.seed + k}'
        size = rng.choice((2, 40, 300, 1500, 3000, 5000))
        if rng.random() < .1:
            size += 1
        base = rng.choice((0x8C010000, 0x8C010000, 0x8C010000, 0x8C010002, 0x8C010001, 0, 0xFFFF0000 - 8 * size - 4000))
        m = Maker(rng, isa.SH4, base, size)
        entries = {base, *(rng.choice((m.somewhere(), rng.choice(m.starts or [base]))) for _ in range(rng.choice((0, 0, 1, 4, 40))))}
        data = bytes(m.data[:rng.choice((size, len(m.data)))])
        compare_dreamcast(data, base, entries, rng.choice((1, 256, 2000, 24576)), what + ' (Dreamcast)')
        # the Saturn: one to four parts, now and then over each other or at an odd address
        parts, entries, at = [], set(), rng.choice((0x06004000, 0x06004000, 0x06004000, 0x06004002, 0x06004001))
        for _ in range(rng.choice((1, 1, 2, 4))):
            m = Maker(rng, isa.SH2, at, rng.choice((40, 400, 1500, 3000)))
            if parts and rng.random() < .5:     # calls into the part before
                for start_ in rng.sample(sorted(entries), min(3, len(entries))):
                    m.align()
                    m.long(start_)
            parts.append((at, bytes(m.data)))
            entries |= {m.base, *(a & 0xFFFFFFFF for a in (m.somewhere() for _ in range(rng.choice((0, 1, 5)))))}
            at += len(m.data) + rng.choice((0, 0, 2, 64, 0x20000, -100))
        if rng.random() < .1:
            parts.insert(rng.randrange(len(parts) + 1), (rng.choice((0x06004000, 0x06004100)), b''))
        compare_saturn(parts, entries, what + ' (Saturn)')
        refused += spoil(rng, temp)
        if k % 20 == 0:
            cut_results(rng, saturn_sh2.Image(parts, []), parts, entries)
for arch, base in ((isa.SH4, 0x8C010000), (isa.SH2, 0x06004000)):
    data = many_pointers(random.Random(o.seed), arch, base)
    if arch == isa.SH4:
        compare_dreamcast(data, base, {base}, 24576, 'many pointers (Dreamcast)')
    else:
        compare_saturn([(base, data)], {base}, 'many pointers (Saturn)')
# a function whose last branch has its slot in the next part, named by a pointer only
split = [(0x06004000, struct.pack('>6H', RTS, NOP, 0x0600, 0x4008, 0xE101, RTS)), (0x0600400C, struct.pack('>2H', NOP, NOP))]
compare_saturn(split, {0x06004000}, 'a slot in the next part')
for wrong in ([(0xFFFF0000, bytes(2))], [(0, bytes(2))] * 65):
    if blood_superh.find(saturn_sh2.Image(wrong, []), wrong, {0}) is not None:
        sys.exit('an image Python has to do was done')
print(', '.join(f'{v:,} {k}' for k, v in totals.items()) + f' the same; {refused} of {o.rounds} spoiled jobs refused, none did harm')
print(', '.join(f'{k} {v:.2f} s' for k, v in times.items()))
folder = os.path.join(REPO, 'tools', 'dreamcast_test')
for path in [os.path.join(folder, n) for n in ('demo.bin', 'family.elf', 'disc.elf', 'saver.elf')] + o.program:
    with open(path, 'rb') as f:
        data = dreamcast.image_of(f.read())
    times.update(dict.fromkeys(times, 0.0))
    n = len(compare_dreamcast(data, dreamcast.BASE, {dreamcast.BASE}, 24576, path))
    print(f'{os.path.basename(path)}: {len(data):,} bytes, {n} functions the same; ' + ', '.join(f'{k} {v:.2f} s' for k, v in times.items()))
