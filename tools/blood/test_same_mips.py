#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""test_same_mips.py - does the Blood lifter find and write exactly what RecompArch's Python MIPS lifter does?

  python test_same_mips.py <RecompArch folder> <recomparch-lift program> [--rounds 300] [--seed 1] [--object FILE.elf ...]
  python test_same_mips.py --help

Each round makes a program for the PlayStation, PS2 (both processors) or PSP: every instruction of its table, the
idioms the finder looks for (stack frames, switch tables, function pointers, data between functions), loads whose
result the next instruction sees, vector prefixes, relocations, imports, code at the limits of every analysis; and
compares every function, block and instruction found and every byte written. --object: also the code of little-endian
ELF files (compiled code, no game's), as each processor. Damaged job files must be refused or finish, never hang.
Stops at the first difference and prints it. What the program hands back must be what Python refuses.
"""
import argparse
import collections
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
ap.add_argument('--rounds', type=int, default=300)
ap.add_argument('--seed', type=int, default=1)
ap.add_argument('--object', action='append', default=[])
o = ap.parse_args()
sys.path.insert(0, os.path.join(os.path.abspath(o.repo), 'tools'))
os.environ['RECOMP_BLOOD_EXE'] = os.path.abspath(o.exe)
os.environ['RECOMP_BLOOD'] = '1'
import blood_mips   # noqa: E402
import blood_run    # noqa: E402
from mips import allegrex, emit, flow, isa, r5900, vfpu     # noqa: E402

VARIANTS = (isa.R3000A, isa.R3000A_IOP, r5900.R5900, allegrex.ALLEGREX)
NOP, JR_RA, SYSCALL = 0, 31 << 21 | 8, 12
counts = collections.Counter()
seen_rows = {v.name: collections.Counter() for v in VARIANTS}


def lui(t, v):
    return 0x3C000000 | t << 16 | v & 0xFFFF


def imm(op, s, t, v):
    return op << 26 | s << 21 | t << 16 | v & 0xFFFF


class Maker:
    """One random program."""

    def __init__(self, rng, variant):
        self.rng, self.v = rng, variant
        self.few = rng.random() < 0.6           # few registers: loads, prefixes and writes meet more often
        self.plain = [r for r in variant.rows if r.flow is None or r.flow == 'sync']
        self.loads = [r for r in variant.rows if r.mem or r.form == 'mfc']
        self.branches = [r for r in variant.rows if r.flow == 'branch']
        self.vector = [r for r in variant.rows if variant is allegrex.ALLEGREX and r.name in allegrex._VECTOR and r.flow is None]
        self.prefix = [r for r in self.vector if r.name.startswith('vpfx')]
        self.base = rng.choice((0x80010000, 0x0FFFFE00, 0x8FFFFE80, 0x00100000, 0x08804000, 0x08804000, 0, 0x00000100, 0xBFC00000, 0xFFF80000))
        self.words, self.starts, self.fix, self.relocs = [], [], [], {}

    def here(self):
        return self.base + 4 * len(self.words)

    def row(self, r, target=None):
        rng = self.rng
        w = rng.getrandbits(32)
        if self.few:
            for at in (21, 16, 11):
                w = w & ~(31 << at) | rng.choice((0, 2, 2, 3, 3, 4, 29, 31)) << at
        if rng.random() < 0.2:
            w &= ~0xFFFF if r.mem or r.form in ('t,s,imm', 't,s,uimm', 't,uimm') else ~0x7C0
        w = w & ~r.mask | r.match
        if r.flow == 'branch':
            w = w & ~0xFFFF | (rng.randint(-40, 40) if target is None else target) & 0xFFFF
        return w & 0xFFFFFFFF

    def one(self):
        """An instruction that isn't a jump."""
        rng, x = self.rng, self.rng.random()
        if x < 0.02:
            return rng.choice((NOP, SYSCALL, 13, rng.getrandbits(32)))
        if self.vector and x < 0.4:
            r = rng.choice(self.prefix if rng.random() < 0.4 else self.vector)
            w = self.row(r)
            if r.name.startswith('vpfx') and rng.random() < 0.3:
                w = r.match | (0xE4 if r.name != 'vpfxd' else 0)      # the prefix that changes nothing
            return w
        if x < 0.35:
            return self.row(rng.choice(self.loads))
        if x < 0.4:
            return imm(9, 29, 29, rng.choice((-32, 32, -8)))
        return self.row(rng.choice(self.plain))

    def jump(self, n_ahead):
        """A jump and its slot, inside the function or to another."""
        rng, x = self.rng, self.rng.random()
        if x < 0.55:
            to = rng.randint(-min(20, len(self.words)), n_ahead)
            self.words.append(self.row(rng.choice(self.branches), to))
        elif x < 0.62:
            self.words.append(rng.choice((4, 4 | 1 << 16)) << 26 & 0xFC000000 | rng.randint(-8, 8) & 0xFFFF)     # beq zero, zero
        elif x < 0.85:
            self.fix.append((len(self.words), rng.choice((2, 3, 3))))
            self.words.append(NOP)
        elif x < 0.93:
            self.words.append(rng.choice((2, 3, 31, 0)) << 21 | rng.choice((8, 8, 31 << 11 | 9, 2 << 11 | 9)) | (rng.random() < 0.1) << 6)
        else:
            self.words.append(rng.choice((SYSCALL, 13)))
            return
        self.words.append(self.one() if rng.random() < 0.97 else rng.choice((0xFFFFFFFF, JR_RA, 0x10000001)))

    def spin(self):
        """A loop on one block that waits for something, or nearly."""
        rng, start = self.rng, len(self.words)
        for _ in range(rng.randint(0, 5)):
            self.words.append(rng.choice((imm(rng.choice((0x23, 0x21, 0x25, 0x37, 0x1E, 0x24)), 4, rng.choice((2, 3)), 8), lui(2, 0x1000),
                                          imm(12, 2, rng.choice((2, 3)), 1), imm(9, 3, 3, 1), 2 << 21 | 3 << 16 | 2 << 11 | 0x21, NOP, self.one())))
        op = rng.choice((4, 5, 6, 7, 0x14, 0x15) if self.v is not isa.R3000A else (4, 5, 6, 7))
        self.words.append(imm(op, 2, 0 if op in (6, 7) else rng.choice((0, 3)), start - len(self.words) - 1))
        self.words.append(rng.choice((NOP, imm(0x23, 4, 2, 0), imm(9, 3, 3, 1), self.one())))

    def switch(self):
        """A jump through a table that the code before it names (or nearly)."""
        rng = self.rng
        b, x, t = rng.sample((2, 3, 4, 5, 8), 3)
        n = rng.randint(1, 12)
        at = len(self.words)
        plan = [('hi', b)]
        if rng.random() < 0.4:
            plan.append(('add', b))
        if rng.random() < 0.8:
            plan.append(('sll', x))
        plan += [('addu', b)] * (rng.random() < 0.9) + [('lw', t)]
        fill = rng.choice((0, 0, 0, 1, 3, 20, 21, 22, 23))
        for k, (what, _) in enumerate(plan):
            self.words.append({'hi': lui(b, 0), 'add': imm(9, b, b, 0), 'sll': x << 16 | x << 11 | 2 << 6 | rng.choice((0, 0, 0, 0, 0, 2, 3)),
                               'addu': b << 21 | x << 16 | b << 11 | 0x21, 'lw': imm(0x23, b, t, 0)}[what])
            for _ in range(fill if k == 0 else rng.random() < 0.2):
                self.words.append(rng.choice((NOP, imm(9, 9, 9, 1), imm(9, 9, 9, 1), self.one())))
        ends = [r for r in self.v.rows if r.flow == 'sync'] + self.prefix
        self.words += [t << 21 | 8, rng.choice((NOP, imm(9, 9, 9, 1), self.one(), self.row(rng.choice(ends))))]
        self.tables.append((at, n, [k for k, _ in plan], b, len(self.words)))

    def function(self):
        rng, start = self.rng, len(self.words)
        self.starts.append(start)
        if rng.random() < 0.7:
            self.words.append(0x27BD0000 | -8 * rng.randint(1, 40) & 0xFFFF)
        parts = rng.randint(1, 9)
        for k in range(parts):
            for _ in range(rng.choice((0, 1, 2, 3, 5, 9))):
                self.words.append(self.one())
            x = rng.random()
            if x < 0.08:
                self.spin()
            elif x < 0.18:
                self.switch()
            elif x < 0.3:
                t = rng.choice((2, 4, 5, 0))
                self.pointers.append(len(self.words))
                self.words += [lui(t, 0), *([self.one()] * (rng.random() < 0.3)), imm(rng.choice((9, 13)), t, rng.choice((4, t)), 0)]
            elif x < 0.95:
                self.jump(8 * (parts - k))
        if rng.random() < 0.9:
            self.words += [JR_RA | rng.choice((0, 0, 0, 0, 0x40, 1 << 16)), self.one() if rng.random() < 0.5 else NOP]
        self.words += [NOP] * rng.choice((0, 0, 0, 1, 2, 5))
        if rng.random() < 0.15:
            self.words += [rng.choice((rng.getrandbits(32), 0xFFFFFFFF, NOP)) for _ in range(rng.randint(1, 6))]

    def address(self):
        """Something a pointer may hold."""
        rng = self.rng
        if rng.random() < 0.6 and self.starts:
            return self.base + 4 * rng.choice(self.starts)
        return self.base + 4 * rng.randrange(max(len(self.words), 1)) + (rng.random() < 0.05)

    def put_address(self, at, t_at, value):
        """The two halves of an address into a lui and the word that adds to it."""
        low = value & 0xFFFF
        signed = self.words[t_at] >> 26 != 13
        self.words[at] = self.words[at] & ~0xFFFF | value + (0x8000 if signed else 0) >> 16 & 0xFFFF
        self.words[t_at] = self.words[t_at] & ~0xFFFF | low
        if self.moving and self.rng.random() < 0.9:
            self.relocs[self.base + 4 * at] = ('hi', value if signed else value - (value & 0x8000))
            self.relocs[self.base + 4 * t_at] = (self.rng.choice(('lo', '16')), value)

    def make(self):
        rng = self.rng
        self.tables, self.pointers = [], []
        self.moving = self.v is allegrex.ALLEGREX and rng.random() < 0.5 or rng.random() < 0.1
        for _ in range(rng.choice((1, 2, 5, 12, 30))):
            self.function()
        if rng.random() < 0.3:
            LIMITS[rng.randrange(len(LIMITS))](self)
        code = len(self.words)
        for at in self.pointers:
            t_at = next(k for k in range(at + 1, len(self.words)) if self.words[k] >> 26 in (9, 13) and self.words[k] & 0xFFFF == 0 or k == at + 2)
            if self.words[t_at] >> 26 in (9, 13):
                if self.words[at] >> 16 & 31 == 0:      # (what "register 0" would hold is taken for an address too)
                    self.words[t_at] = self.words[t_at] & ~(31 << 21)
                self.put_address(at, t_at, self.address())
        for at, n, plan, b, after in self.tables:
            place = len(self.words)
            self.words += [self.base + 4 * min(max(after + rng.randint(-10, 30), 0), code) for _ in range(n)]
            if rng.random() < 0.8:
                self.words.append(rng.choice((0, 0xFFFFFFFF, 5)))
            value = self.base + 4 * place + rng.choice((0, 0, 0, 0, 2, 16 * (place % 2)))
            lw = next(k for k in range(after - 3, at, -1) if self.words[k] >> 26 == 0x23)
            extra = 0
            if 'add' in plan:
                add = next((k for k in range(at, lw) if self.words[k] == imm(9, b, b, 0)), None)
                if add is not None:
                    extra = rng.randint(-0x8000, 0x7FFF)
                    self.words[add] |= extra & 0xFFFF
            low = value - extra
            self.words[at] = self.words[at] & ~0xFFFF | low + 0x8000 >> 16 & 0xFFFF
            self.words[lw] = self.words[lw] & ~0xFFFF | low & 0xFFFF
        for at, op in self.fix:
            to = self.address() & ~3
            self.words[at] = op << 26 | to >> 2 & 0x3FFFFFF
            if self.moving and rng.random() < 0.8:
                self.relocs[self.base + 4 * at] = ('26', to)
        self.words += [rng.choice((self.address(), self.address(), 0, rng.getrandbits(32))) for _ in range(rng.choice((0, 3, 20)))]
        for a in list(self.relocs):
            if rng.random() < 0.02:     # what the loader changes isn't what the instruction has
                self.relocs[a] = (rng.choice(('hi', 'lo', '16', '26', '32')), self.address())
        if self.moving:
            for _ in range(rng.randint(0, 12)):
                self.relocs[self.base + 4 * rng.randrange(len(self.words))] = (rng.choice(('hi', 'lo', '16', '26', '32')), self.address())
        return self.program()

    def program(self):
        rng = self.rng
        cuts = sorted({0, len(self.words), *(rng.randrange(len(self.words) + 1) for _ in range(rng.choice((0, 0, 0, 1, 3))))})
        data = struct.pack(f'<{len(self.words)}I', *self.words)
        pieces = []
        for lo, hi in zip(cuts, cuts[1:]):
            gap = rng.choice((0, 0, 0, 1, 2, 9)) if hi != len(self.words) else 0
            part = data[4 * lo:max(4 * (hi - gap), 4 * lo)] + b'\1' * (rng.choice((0, 0, 1, 3)) if gap else 0)
            end = 4 * lo + len(part) // 4 * 4
            inside = {a: r for a, r in self.relocs.items() if 4 * lo <= a - self.base < end}
            pieces.append((self.base + 4 * lo, part, inside if self.moving else None))
        rng.shuffle(pieces)
        entries = [self.base + 4 * rng.choice(self.starts) for _ in range(rng.choice((1, 1, 2, 5)))]
        entries += [rng.choice((self.address(), 0xFFFFFFFC, 1, self.base + 4 * len(self.words), self.base - 4)) for _ in range(rng.choice((0, 0, 3)))]
        imports = {}
        if self.v is allegrex.ALLEGREX and rng.random() < 0.6 or rng.random() < 0.05:
            for _ in range(rng.randint(1, 6)):
                imports[self.address() & ~3] = (rng.choice(('sceLib', 'a "b"\\\n', 'sce\xe4\u20ac$x', '')), rng.getrandbits(32))
        return lambda: flow.Program(self.v, [flow.Piece(b, d, relocs=r) for b, d, r in pieces], entries,
                                    max_block=self.max_block, imports=imports)

    @property
    def max_block(self):
        if not hasattr(self, '_max'):
            self._max = self.rng.choice((256, 256, 256, 1, 2, 3, 7))
        return self._max


# ---- code at the limits of the finder and the writer ----
def near(rng, n):
    return n + rng.randint(-3, 3)


def long_block(m):
    """max_block, and straight code nobody takes for a function."""
    m.starts.append(len(m.words))
    m.words += [imm(9, 29, 29, -8)] * (m.rng.random() < 0.7) + [imm(9, 2, 2, 1)] * near(m.rng, m.rng.choice((255, 254, 510, 1021, 1022, 1023))) + [JR_RA, NOP]


def many_blocks(m):
    """The 64 blocks a guess is judged by, then something that is no code."""
    m.starts.append(len(m.words))
    m.words.append(imm(9, 29, 29, -8))
    for _ in range(near(m.rng, 63)):
        m.words += [imm(5, 2, 0, 1), NOP]
    m.words += [m.rng.choice((0xFFFFFFFF, 8)), NOP]


def many_blocks_backwards(m):
    """The same, where the blocks looked at first are the ones behind the branches."""
    m.starts.append(len(m.words))
    n = near(m.rng, 32)
    m.words.append(imm(9, 29, 29, -8))
    first = len(m.words)
    for k in range(n):
        m.words += [imm(5, 2, 0, 2 * (n - k) - 2 + 3 * k + 1), NOP]
    m.words += [JR_RA, NOP, 0xFFFFFFFF][:2]
    for k in range(n):
        m.words += [imm(9, 2, 2, k), JR_RA, NOP]
    if m.rng.random() < 0.5:
        m.words[first + m.rng.randrange(2 * n)] = 0xFFFFFFFF


def big_table(m):
    """1024 cases, and the bytes a case may lie away."""
    m.starts.append(len(m.words))
    m.words += [lui(2, 0), 2 << 21 | 3 << 16 | 2 << 11 | 0x21, imm(0x23, 2, 2, 0), 2 << 21 | 8, NOP]
    at, n = len(m.words) - 5, near(m.rng, 1024)
    m.words += [JR_RA, NOP] * near(m.rng, n)
    place = m.base + 4 * len(m.words)
    m.words += [m.base + 4 * (at + 5 + 2 * k) for k in range(n)] + [0]
    m.words[at] |= place + 0x8000 >> 16 & 0xFFFF
    m.words[at + 2] |= place & 0xFFFF


def far_table(m):
    m.starts.append(len(m.words))
    m.words += [lui(2, 0), imm(0x23, 2, 2, 0), NOP, 2 << 21 | 8, NOP]
    at, far = len(m.words) - 5, 0x8000 + m.rng.randint(-2, 2)
    place = m.base + 4 * len(m.words)
    m.words += [place - 8 + 4 * k for k in (6, far, 6)] + [0]
    m.words += [JR_RA, NOP] * (far // 2 + 4)
    m.words[at] |= place + 0x8000 >> 16 & 0xFFFF
    m.words[at + 1] |= place & 0xFFFF


LIMITS = [long_block, long_block, many_blocks, many_blocks_backwards, big_table, far_table]


# ---- comparing ----
def python(call):
    """What Python makes, or the error it stops with."""
    try:
        return call(), None
    except (ValueError, IndexError, struct.error, OverflowError) as e:
        return None, e


def lifted(make, scan, options, what, may_give_up=False):
    """Finds and writes one program both ways."""
    a, b = make(), make()
    python(lambda: a._find(scan))
    found = blood_mips.find(b, scan)
    if found is None:
        assert may_give_up, f'{what}: the finder handed it back'
        counts['found by Python only'] += 1
        b.functions = a.functions
    else:
        b.functions = found
        blood_mips.same_functions(a.functions, found)
    name = options.get('name', 'main')
    head = f'{options.get("head", "")}/* {name} */\n'
    rest = options.get('per_file', 400), options.get('check', 'block')
    files, error = python(lambda: emit._write(a, name, head, *rest, '.c'))
    texts = blood_mips.write(b, name, head, *rest, emit._string)
    if texts is None:
        assert error, f'{what}: the writer handed it back'
        counts['refused by both'] += 1
        return a
    assert not error, f'{what}: Python refuses it: {error}'
    blood_mips.same_files(files, dict(zip(files, texts)))
    assert len(files) == len(texts), what
    counts['programs'] += 1
    counts['functions'] += len(a.functions)
    for f in a.functions:
        for block in f.blocks.values():
            counts['blocks'] += 1
            counts['instructions'] += len(block.insns)
            for i in block.insns:
                seen_rows[a.variant.name][i.op] += 1
    counts['characters'] += sum(map(len, texts))
    return a


def damaged(rng, make):
    """Job files that are cut off or have wrong numbers in them: an error or any result, but always an end."""
    prog = make()
    jobs, run = [], blood_run.start
    blood_run.start = lambda what, data: jobs.append((what, data))
    blood_mips.find(prog, True)
    prog._find(True)
    blood_mips.write(prog, 'main', 'x', 400, 'block', emit._string)
    blood_run.start = run
    with tempfile.TemporaryDirectory() as folder:
        source, result = os.path.join(folder, 'job'), os.path.join(folder, 'result')
        for what, data in jobs:
            for _ in range(6):
                bad = bytearray(data)
                x = rng.random()
                if x < 0.4:
                    del bad[rng.randrange(len(bad)):]
                else:
                    for _ in range(rng.choice((1, 1, 3))):
                        at = rng.randrange(min(len(bad), 80) if rng.random() < 0.3 else len(bad)) & ~3
                        bad[at:at + 4] = struct.pack('<I', rng.choice((0, 1, 0xFFFFFFFF, 0x7FFFFFFF, len(data), rng.getrandbits(32), rng.getrandbits(8))))
                with open(source, 'wb') as f:
                    f.write(bad)
                end = subprocess.run([os.environ['RECOMP_BLOOD_EXE'], what, source, result], capture_output=True, timeout=60).returncode
                counts[f'damaged jobs, exit code {end}'] += 1
                assert end in (0, 1), f'exit code {end} on a damaged {what} job (kept in /tmp/bad_job): {open("/tmp/bad_job", "wb").write(bad)}'


def by_hand(words, entries=(0,), base=0x80010000):
    return lambda v: lambda: flow.Program(v, [flow.Piece(base, struct.pack(f'<{len(words)}I', *words))], [base + 4 * e for e in entries])


def special():
    """Programs that are nothing, and one with more blocks than the finder walks through."""
    for v in VARIANTS[:1]:      # block after block, each with a call of its own: how far the finder goes
        for n in (19999, 20000, 20001, 20002):
            calls = [x for k in range(n) for x in (3 << 26 | 0x10000 + 2 * n + 2 * k & 0x3FFFFFF, NOP)]
            lifted(by_hand(calls + [JR_RA, NOP] * n, base=0x00040000)(v), False, {}, f'{v.name}: {n} calls')
    for v in VARIANTS:
        for words in ((), (NOP,), (JR_RA,), (JR_RA, NOP), (0xFFFFFFFF,), (0x08004000, NOP), (JR_RA, JR_RA), (0x1000FFFF, NOP)):
            lifted(by_hand(words)(v), True, {}, f'{v.name} {words}')
        lifted(lambda: flow.Program(v, [], [0]), True, {}, 'no pieces')
        lifted(lambda: flow.Program(v, [flow.Piece(0x1000, b'\1\2\3')], [0x1000]), False, {}, 'no whole word')
        frame = imm(9, 29, 29, -8)
        for n in range(1019, 1027):     # straight code nobody takes for a function
            lifted(by_hand([JR_RA, NOP, frame] + [imm(9, 2, 2, 1)] * n + [JR_RA, NOP])(v), True, {}, f'{v.name}: {n} straight')
        for n in range(60, 68):         # what a guess looks at
            lifted(by_hand([JR_RA, NOP, frame] + [imm(5, 2, 0, 1), NOP] * n + [0xFFFFFFFF, NOP])(v), True, {}, f'{v.name}: {n} blocks')
        # a function with 20001 blocks; and one where also data leads into it
        words = [imm(5, 2, 0, 1), NOP] * 20010 + [2 << 21 | 8, NOP, JR_RA, NOP] + [NOP] * 4
        lifted(by_hand(words)(v), True, {}, f'{v.name}: 20010 blocks')
        a = lifted(by_hand([2 << 21 | 8, NOP] + words + [0x80010008], )(v), True, {}, f'{v.name}: 20010 blocks behind a switch', True)
        assert len(a.functions) == 1
    assert counts['found by Python only'] >= 1


def sections(path):
    """(entry, [(address, bytes)]) of a linked little-endian ELF, without what isn't loaded."""
    with open(path, 'rb') as f:
        d = f.read()
    entry, _, at = struct.unpack_from('<3I', d, 24)
    n, = struct.unpack_from('<H', d, 48)
    rows = [struct.unpack_from('<10I', d, at + 40 * i) for i in range(n)]
    return entry, sorted((r[3], d[r[4]:r[4] + r[5]]) for r in rows if r[1] == 1 and r[2] & 2 and r[5])


def main():
    started = time.time()
    for path in o.object:
        entry, parts = sections(path)
        assert parts and not any(a & 3 for a, _ in parts), path
        for v in VARIANTS:
            for check in ('block', 'taken'):
                lifted(lambda: flow.Program(v, [flow.Piece(*p) for p in parts], [entry]), True, {'check': check}, f'{path} as {v.name}')
        print(f'{path}: the same for {len(VARIANTS)} processors')
    special()
    for n in range(o.rounds):
        rng = random.Random(o.seed * 1000003 + n)
        v = VARIANTS[n % 4 if n % 3 else 3]
        make = Maker(rng, v).make()
        options = {'name': rng.choice(('main', 'm0', 'found_1')), 'per_file': rng.choice((1, 2, 7, 400)), 'check': rng.choice(('block', 'taken')),
                   'head': rng.choice(('', '#include "x.h"\n'))}
        try:
            lifted(make, rng.random() < 0.9, options, f'round {n}')
            if n % 10 == 0:
                damaged(rng, make)
        except BaseException:
            print(f'--- round {n}, seed {o.seed}, {v.name}, {options}')
            raise
    print(', '.join(f'{v} {k}' for k, v in counts.items()), f'in {time.time() - started:.0f} s; all the same')
    for v in VARIANTS:
        ops = {r.name for r in v.rows}
        missing = sorted(ops - set(seen_rows[v.name]))
        print(f'{v.name}: {len(ops) - len(missing)} of {len(ops)} instructions' + (f', never {" ".join(missing)}' if missing else ''))
    assert vfpu.ROWS


if __name__ == '__main__':
    main()
