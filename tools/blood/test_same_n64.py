#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""test_same_n64.py - does the Blood program find exactly what RecompArch's N64 finder (tools/mips/n64_finder.py) does?

  python test_same_n64.py <RecompArch folder> <recomparch-lift program> [--rounds 500] [--seed 1] [--object FILE.elf ...]
  python test_same_n64.py --help

Each round makes a program of functions as compilers write them, and nearly: stack frames, bounded switches whose index
goes over the stack or through a loop, shared and unproven tables, calls that never come back, endings that jump back,
shared endings, holes, fillers, data and addresses of code in between, words changed at random; often one that runs
beside another program. Compared are functions, blocks, instructions, tables, unknown jumps, calls and the steps
counted. --object: also the code of big-endian ELF files (compiled code, no game's). Damaged job files must be refused
or finish. What the program hands back must be what reaches one of the finder's limits.
Stops at the first difference and prints it.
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
ap.add_argument('--rounds', type=int, default=500)
ap.add_argument('--seed', type=int, default=1)
ap.add_argument('--object', action='append', default=[])
o = ap.parse_args()
sys.path.insert(0, os.path.join(os.path.abspath(o.repo), 'tools'))
os.environ['RECOMP_BLOOD_EXE'] = os.path.abspath(o.exe)
os.environ['RECOMP_BLOOD'] = '1'
import blood_mips   # noqa: E402
import blood_run    # noqa: E402
from mips import flow, vr4300     # noqa: E402
from mips.n64_finder import N64Program  # noqa: E402

NOP, RETURN = 0, 0x03E00008
SP, RA = 29, 31
counts = collections.Counter()


def imm(op, s, t, v):
    return op << 26 | s << 21 | t << 16 | v & 0xFFFF


def reg(funct, s, t, d, sa=0):
    return s << 21 | t << 16 | d << 11 | sa << 6 | funct


class Maker:
    def __init__(self, rng, known=None):
        self.rng, self.known = rng, known           # known: another program, and where its code lies
        self.base = rng.choice((0x80001000, 0x80001000, 0x80246000, 0x80000400, 0x00000000, 0x00002000, 0x807FF000))
        self.words, self.starts, self.calls, self.tables, self.pointers, self.ends = [], [], [], [], [], []
        self.held = []          # (lui, lw) that load an address from a word behind their function
        self.plain = [r for r in vr4300.VR4300.rows if r.flow is None]

    def op(self):
        """An instruction that does something harmless, or anything."""
        rng = self.rng
        a, b, c = (rng.choice((2, 3, 4, 5, 6, 8, 16, 17)) for _ in range(3))
        x = rng.random()
        if x < 0.03:
            r = rng.choice(self.plain)
            return rng.getrandbits(32) & ~r.mask & ~vr4300._unused_bits(r) & 0xFFFFFFFF | r.match
        return rng.choice((reg(0x21, a, b, c), reg(0x25, a, 0, c), reg(0x2D, a, 0, c), imm(9, a, b, rng.randint(-99, 99)), imm(12, a, b, rng.choice((7, 15, 3))),
                           imm(0x23, SP, b, 4 * rng.randint(0, 9)), imm(0x2B, SP, b, 4 * rng.randint(0, 9)), imm(0x3F, SP, b, 8 * rng.randint(0, 4)),
                           imm(0x37, SP, b, 8 * rng.randint(0, 4)), imm(0x29, SP, b, rng.randint(0, 20) * 2), imm(0x23, a, b, 4 * rng.randint(0, 99)),
                           reg(0x2B, a, b, c), imm(11, a, b, rng.randint(1, 20)), imm(14, a, b, 1), reg(0, 0, b, c, 2), reg(0x3C, 0, b, c), reg(0x3E, 0, b, b),
                           reg(0x3F, 0, b, c, rng.choice((0, 0, 1))), reg(0x38, 0, b, c, 2), imm(13, a, b, rng.choice((0, 5))), imm(0x19, a, b, 4), imm(0x31, a, b, 8), NOP))

    def ops(self, most):
        self.words += [self.op() for _ in range(self.rng.randint(0, most))]

    def call(self, where=None):
        self.calls.append((len(self.words), 3, where))
        self.words += [NOP, self.op()]

    def leave(self):
        """How a function ends."""
        rng, x = self.rng, self.rng.random()
        back = [imm(9, SP, SP, self.frame)] if self.frame else []
        if self.frame:
            self.words.append(imm(0x23, SP, RA, self.frame - 4))
        if x < 0.62:
            self.words += [RETURN, *(back or [self.op()])] if rng.random() < 0.7 else [*back, RETURN, NOP]
        elif x < 0.72:                  # another function does the rest
            self.calls.append((len(self.words) + (0 if rng.random() < 0.5 else len(back)), 2, None))
            self.words += [NOP, *(back or [NOP])] if self.calls[-1][0] == len(self.words) else [*back, NOP, NOP]
        elif x < 0.8 and self.ends:     # a shared ending
            end = rng.choice(self.ends)
            if rng.random() < 0.2:      # (which it calls as well)
                self.calls.append((len(self.words), 3, end))
                self.words += [NOP, NOP]
            self.words += [imm(4, 0, 0, end - len(self.words) - 1), NOP]
        elif x < 0.94:                  # nothing: the last call never comes back
            self.words = self.words[:-1] if back else self.words
            self.call(rng.choice((None, 'endless')))
        else:                           # forever
            self.words += [imm(4, 0, 0, -rng.randint(1, 3)), NOP]

    def way(self, x, at, n, out):
        """One of two ways to a switch: the index comes from somewhere, and is compared, or cut to size, or not."""
        rng, words = self.rng, self.words
        y = rng.choice((6, 7, 16))
        words += rng.choice(([], [reg(0x25, y, 0, x)], [imm(9, y, x, -1)], [imm(12, y, x, rng.choice((3, 7)))], [imm(15, 0, x, 0x8010), imm(0x23, x, x, 64)],
                             [imm(15, 0, x, 0x8010), imm(0x23, x, x, 64)], [imm(0x23, SP, x, 16)], [imm(0x23, 4, x, 8)]))
        if rng.random() < 0.8:
            words.append(imm(11, x, at, n + rng.choice((0, 0, 0, 1, -1))))
            out.append((len(words), 4, at, 0))
            words += [NOP, NOP]

    def switch(self):
        rng = self.rng
        x, y, at, t = rng.sample((2, 3, 4, 5, 6, 8, 9), 4)
        if rng.random() < 0.3:
            x = rng.choice((16, 17, 28, 30))
        n = rng.choice((3, 4, 5, 8, 9))
        out, words = [], self.words
        how = rng.random()
        if rng.random() < 0.3:          # two ways with an index each
            w = len(words)
            words += [NOP, NOP]
            self.way(x, at, n, out)
            over = len(words)
            words += [NOP, NOP]
            words[w] = imm(rng.choice((4, 5)), 4, 0, len(words) - w - 1)
            self.way(x, at, n, out)
            words[over] = imm(4, 0, 0, len(words) - over - 1)
            how = rng.choice((how, 1)) if out else how
        if how == 1:
            pass
        elif how > 0.96:                # cut to size, and on one of two ways compared with just that size
            words += [imm(12, x, x, 7), imm(rng.choice((4, 5)), 16, 0, 4), NOP, imm(11, x, at, rng.choice((8, 8, 7, 9)))]
            out.append((len(words), 4, at, 0))
            words += [NOP, NOP]
        elif how < 0.03:                # (a bound that says nothing)
            words.append(imm(11, x, at, rng.choice((0, -1, -n, 0x8000))))
            out.append((len(words), 4, at, 0))
        elif how < 0.5:
            words.append(imm(11, x, at, n))                 # sltiu at, x, n; beq at, zero, default
            out.append((len(words), rng.choice((4, 4, 0x14)), at, 0))
        elif how < 0.65:
            words += [imm(9, 0, y, n), reg(0x2B, x, y, at)]
            out.append((len(words), rng.choice((4, 0x14)), at, 0))
        elif how < 0.8:
            words += [imm(9, 0, y, n - 1), reg(0x2B, y, x, at)]     # y < x: outside
            out.append((len(words), rng.choice((5, 0x15)), at, 0))
        elif how < 0.9:
            words += [imm(11, x, at, n), imm(14, at, at, 1)]
            out.append((len(words), 5, at, 0))
        else:
            words.append(imm(12, x, x, rng.choice((3, 7))))
        if out and out[-1][0] == len(words) and how <= 0.96:
            words += [NOP, rng.choice((NOP, reg(0, 0, x, t, 2), self.op()))]
        if rng.random() < 0.25:         # over the stack
            words += [imm(0x2B, SP, x, 16), *([self.op()] * rng.randint(0, 2)), imm(rng.choice((0x23, 0x23, 0x27)), SP, x, 16)]
        if rng.random() < 0.1:
            self.call()
        if rng.random() < 0.08:         # (shifted there and back)
            by = rng.choice((2, 4))
            words += [reg(0x38, 0, x, x, by), reg(0x3A, 0, x, x, by)]
        if rng.random() < 0.15:
            words += [reg(0x3C, 0, x, x), reg(0x3E, 0, x, x)]       # (the upper half cleared)
        if rng.random() < 0.1:
            self.ops(2)
        wide = rng.random() < 0.05
        place = len(words)
        words += [imm(15, 0, at, 0), reg(0x38 if wide else rng.choice((0, 0, 0x38)), 0, x, y, 3 if wide else 2 if rng.random() < 0.95 else 3),
                  *([imm(9, at, at, 0)] * (rng.random() < 0.3)), reg(rng.choice((0x21, 0x2D)), at, y, at)]
        load = len(words)
        words += [imm(0x37 if wide else rng.choice((0x23, 0x23, 0x27)), at, t, 0), rng.choice((t << 21 | 8,) * 9 + (t << 21 | 31 << 11 | 9,)), NOP]
        cases, first = [], len(words)
        ways = []
        for k in range(rng.randint(1, n)):
            cases.append(len(words))
            self.ops(4)
            z = rng.random()
            if z < 0.6:
                ways.append(len(words))
                words += [NOP, self.op()]
            elif z < 0.7:
                self.leave()
            elif z < 0.8:
                self.call()
            elif z < 0.85:
                words += [imm(4, 0, 0, place - 5 - len(words)), NOP]    # a loop around the switch
        end = len(words)
        for w, op_, a, b in out:
            words[w] = imm(op_, a, b, end - w - 1 + rng.choice((0,) * 9 + (1,)))
        for w in ways:
            words[w] = imm(4, 0, 0, end - w - 1) if rng.random() < 0.7 else ('j', end)
        self.tables.append((place, load, n, cases, first, wide, rng.random()))

    def part(self, depth=0):
        rng, x = self.rng, self.rng.random()
        self.ops(5)
        words = self.words
        if x < 0.2:
            self.call()
        elif x < 0.24:
            words += [imm(0x23, 4, 25, 0), 25 << 21 | 31 << 11 | 9, NOP]
        elif x < 0.34:
            self.switch()
        elif x < 0.4:                                   # an address of code
            t = rng.choice((4, 5, 2))
            self.pointers.append((len(words), len(words) + 1))
            words += [imm(15, 0, t, 0), imm(rng.choice((9, 13)), t, 4, 0)]
        elif depth < 3 and x < 0.7:                     # if, with or without else
            w = len(words)
            words += [NOP, self.op()]
            self.part(depth + 1)
            if rng.random() < 0.3:
                self.leave()
            words[w] = imm(rng.choice((4, 5, 0x14, 0x15, 6, 7)), rng.choice((2, 4, 5)), 0, len(words) - w - 1)
        elif depth < 3 and x < 0.85:                    # a loop, sometimes entered at its test
            w = len(words)
            enter = rng.random() < 0.3
            words += [NOP, NOP] * enter
            top = len(words)
            self.part(depth + 1)
            if enter:
                words[w] = imm(4, 0, 0, len(words) - w - 1)
            words += [imm(rng.choice((5, 0x15, 7)), rng.choice((2, 4, 16)), 0, top - len(words) - 1), self.op()]
        elif x < 0.87:                                  # through a variable that lies in between
            self.held.append(len(words))
            words += [imm(15, 0, 2, 0), imm(0x23, 2, 2, 0), 2 << 21 | rng.choice((8, 31 << 11 | 9)), NOP]
        elif x < 0.9:                                   # over a hole, by a jump
            w = len(words)
            words += [('j', 0), NOP]
            if rng.random() < 0.5:
                self.leave()
            else:
                self.ops(3)
                words += [imm(4, 0, 0, w - 2 - len(words)), NOP]
            words[w] = 'j', len(words) - (rng.random() < 0.2)   # (or into its last slot)

    def function(self):
        rng = self.rng
        self.starts.append(len(self.words))
        self.frame = rng.choice((0, 0, 24, 32, 40, 72))
        if self.frame:
            if rng.random() < 0.2:      # (the frame comes after some others: the finder looks at the first eight)
                self.words += [reg(0x25, 4, 0, 2)] * rng.randint(5, 9)
            self.words += [imm(rng.choice((9, 9, 0x19)), SP, SP, -self.frame), imm(0x2B, SP, RA, self.frame - 4)]
        for _ in range(rng.choice((0, 1, 1, 2, 3, 6))):
            self.part()
        if rng.random() < 0.3:
            self.ends.append(len(self.words))
        self.leave()
        if rng.random() < 0.05:         # an ending nothing reaches
            self.words += [imm(4, 0, 0, -rng.randint(2, 9)), NOP]
        for w in self.held:
            at = self.base + 4 * len(self.words)
            self.words[w] |= at + 0x8000 >> 16 & 0xFFFF
            self.words[w + 1] |= at & 0xFFFF
            self.words += [self.base + 4 * rng.randrange(len(self.words))] + [NOP] * rng.choice((0, 0, 0, 1, 2))
        self.held = []
        filler = rng.choice((0, 0, 0, 0, 0xFFFFFFFF, 0x0000000D))
        while len(self.words) & 3 and rng.random() < 0.8:
            self.words.append(filler)
        if rng.random() < 0.06:         # data
            self.words += [rng.choice((rng.getrandbits(32), 0x3F800000, 0x41200000, 0)) for _ in range(rng.randint(1, 12))]

    def address(self, exact=0.8):
        rng = self.rng
        x = rng.random()
        if self.known and rng.random() < 0.3:
            prog, lo, hi = self.known
            return rng.choice((lo, hi, hi, hi - 4, lo - 4, hi + 4, rng.choice(prog.functions).start, rng.randrange(lo, hi + 1) & ~3)) & 0xFFFFFFFF
        if x < 0.06:
            return rng.choice((0x80000000, 0x80700000, 0x80800000, 0x80002000, 0x90000000))
        if x < exact:
            return self.base + 4 * rng.choice(self.starts)
        return self.base + 4 * rng.randrange(len(self.words))

    def make(self, elsewhere):
        rng = self.rng
        if rng.random() < 0.3:          # start code: the stack, and off
            self.starts.append(0)
            self.words += [imm(15, 0, SP, 0x8040), imm(9, SP, SP, rng.choice((0, -16)))][:rng.randint(1, 2)]
            self.calls.append((len(self.words), 2, None))
            self.words += [NOP, NOP]
        for _ in range(rng.choice((1, 2, 4, 8, 20))):
            self.function()
        endless = len(self.words)
        self.starts.append(endless)
        self.words += [imm(9, SP, SP, -24), 0, NOP, imm(4, 0, 0, -1), NOP]
        self.words[endless + 1] = NOP
        words, code = self.words, len(self.words)
        for place, load, n, cases, first, wide, x in self.tables:
            at = len(words)
            listed = [self.base + 4 * rng.choice(cases) if rng.random() < 0.98 else self.address() for _ in range(n)]
            words += [v for t in listed for v in ((0xFFFFFFFF, t) if wide else (t,))]
            if x < 0.2:
                at -= n // 2        # (into the table before it)
            elif x < 0.6:
                words += [0] * rng.randint(0, 3)
            where = self.base + 4 * max(at, 0)
            add = next((k for k in range(place, load) if words[k] >> 26 == 9 and words[k] & 0xFFFF == 0 and words[k] >> 21 & 31 == words[k] >> 16 & 31), None)
            words[place] |= where + 0x8000 >> 16 & 0xFFFF
            words[load if add is None else add] |= where & 0xFFFF
        for w, op, where in self.calls:
            to = self.address(0.97) if where is None else self.base + 4 * (endless if where == 'endless' else where)
            if isinstance(words[w], int):
                words[w] = op << 26 | to >> 2 & 0x3FFFFFF
        for hi, lo in self.pointers:
            to = self.address()
            signed = words[lo] >> 26 == 9
            words[hi] = words[hi] & ~0xFFFF | to + 0x8000 * signed >> 16 & 0xFFFF
            words[lo] = words[lo] & ~0xFFFF | to & 0xFFFF
        words += [rng.choice((self.address(), 0, rng.getrandbits(32))) for _ in range(rng.choice((0, 2, 9)))]
        words[:] = [2 << 26 | self.base + 4 * w[1] >> 2 & 0x3FFFFFF if isinstance(w, tuple) else w & 0xFFFFFFFF for w in words]
        if rng.random() < 0.4:
            for _ in range(rng.randint(1, 5)):
                at = rng.randrange(len(words))
                words[at] = rng.choice((words[at] ^ 1 << rng.randrange(32), NOP, RETURN, rng.choice(words), 0xFFFFFFFF, 0x42000018, 0xC))
        cuts = sorted({0, len(words), *([rng.randrange(1, len(words))] if rng.random() < 0.1 and len(words) > 1 else ())})
        gap = rng.choice((0, 0, 1, 5))
        data = struct.pack(f'>{len(words)}I', *words)
        pieces = [(self.base + 4 * lo, data[4 * lo:max(4 * (hi - (gap if hi < len(words) else 0)), 4 * lo)] + b'\7' * (rng.random() < 0.1)) for lo, hi in zip(cuts, cuts[1:])]
        entries = [] if elsewhere and rng.random() < 0.7 else [self.base + 4 * rng.choice(self.starts) for _ in range(rng.choice((1, 1, 1, 3)))]
        if rng.random() < 0.05:
            entries.append(self.address() + rng.choice((0, 1)))
        most = rng.choice((256, 256, 256, 256, 5))
        return lambda: N64Program(vr4300.VR4300, [flow.Piece(*p) for p in pieces], entries, elsewhere, most)


def beside(prog, rng):
    """What n64_code.py tells about the first piece."""
    lo = prog.pieces[0].base
    span = lo, rng.choice((prog.code_end, prog.pieces[0].end, prog.pieces[0].end + 64))

    def elsewhere(t):
        return prog.good(t) if span[0] <= t < span[1] else None
    elsewhere.known = prog, *span
    return elsewhere


def compare(make, scan, what):
    a, b = make(), make()
    a._find(scan)
    made = blood_mips.find_n64(b, scan)
    if made is None:
        assert not a.complete, f'{what}: handed back'
        counts['left to Python at a limit'] += 1
        return a
    assert a.complete, f'{what}: Python reaches a limit'
    blood_mips.same_n64(a, made)
    counts['programs'] += 1
    counts['functions'] += len(a.functions)
    counts['blocks'] += sum(len(f.blocks) for f in a.functions)
    counts['instructions'] += sum(len(b.insns) for f in a.functions for b in f.blocks.values())
    counts['tables'] += len(a.tables)
    counts['unknown jumps'] += len(a.unknown_jumps)
    counts['calls that never come back'] += len(a.no_return)
    counts['steps'] += a.steps
    return a


def damaged(rng, make):
    jobs, run = [], blood_run.start
    blood_run.start = lambda what, data: jobs.append((what, data))
    blood_mips.find_n64(make(), True)
    blood_run.start = run
    with tempfile.TemporaryDirectory() as folder:
        source, result = os.path.join(folder, 'job'), os.path.join(folder, 'result')
        for what, data in jobs * 8:
            bad = bytearray(data)
            if rng.random() < 0.4:
                del bad[rng.randrange(len(bad)):]
            else:
                for _ in range(rng.choice((1, 1, 4))):
                    at = rng.randrange(min(len(bad), 60) if rng.random() < 0.3 else len(bad)) & ~3
                    bad[at:at + 4] = struct.pack('<I', rng.choice((0, 1, 0xFFFFFFFF, len(data), rng.getrandbits(32), rng.getrandbits(8))))
            with open(source, 'wb') as f:
                f.write(bad)
            end = subprocess.run([os.environ['RECOMP_BLOOD_EXE'], what, source, result], capture_output=True, timeout=120).returncode
            counts[f'damaged jobs, exit code {end}'] += 1
            assert end in (0, 1), f'exit code {end} on a damaged job (kept in /tmp/bad_job): {open("/tmp/bad_job", "wb").write(bad)}'


def sections(path):
    """(entry, [(address, bytes)]) of a linked big-endian ELF, without what isn't loaded."""
    with open(path, 'rb') as f:
        d = f.read()
    entry, _, at = struct.unpack_from('>3I', d, 24)
    n, = struct.unpack_from('>H', d, 48)
    rows = [struct.unpack_from('>10I', d, at + 40 * i) for i in range(n)]
    return entry, sorted((r[3], d[r[4]:r[4] + r[5]]) for r in rows if r[1] == 1 and r[2] & 2 and r[5])


def special():
    make = lambda *words: lambda: N64Program(vr4300.VR4300, [flow.Piece(0x80001000, struct.pack(f'>{len(words)}I', *words))], [0x80001000])   # noqa: E731
    for words in ((), (NOP,), (RETURN,), (RETURN, NOP), (RETURN, RETURN), (0x42000018,), (RETURN, 0x42000018), (0xFFFFFFFF, 0), (0x08000400, NOP), (0x0C000400, NOP),
                  (0x04110001, NOP, RETURN, NOP), (0x04110001, 0x42000018, RETURN, NOP), (0x1000FFFF, NOP), (NOP,) * 9):
        for scan in (True, False):
            compare(make(*words), scan, f'{words}')
    compare(lambda: N64Program(vr4300.VR4300, [], [0]), True, 'nothing')
    kept = N64Program.STEPS_A_FUNCTION, N64Program.STEPS_A_WORD, N64Program.STEPS_MORE
    words = [RETURN, NOP, *[imm(4, 4, 0, 1), NOP] * 20, RETURN, NOP, RETURN, NOP]
    try:
        for N64Program.STEPS_A_FUNCTION in range(1, 1000, 13):      # (up to the limit is all right, above it isn't)
            compare(make(*words), True, 'a limit for a function')
        N64Program.STEPS_A_FUNCTION, N64Program.STEPS_A_WORD = kept[0], 0
        for N64Program.STEPS_MORE in range(1, 4000, 13):
            compare(make(*words), True, 'a limit for a program')
        x = make(*words)()
        x._find(True)
        for n in (x.steps - 1, x.steps):
            N64Program.STEPS_MORE = n
            assert compare(make(*words), True, 'exactly the limit').complete == (n == x.steps)
    finally:
        N64Program.STEPS_A_FUNCTION, N64Program.STEPS_A_WORD, N64Program.STEPS_MORE = kept


def main():
    started = time.time()
    for path in o.object:
        entry, parts = sections(path)
        compare(lambda: N64Program(vr4300.VR4300, [flow.Piece(*p) for p in parts], [entry]), True, path)
        compare(lambda: N64Program(vr4300.VR4300, [flow.Piece(*p) for p in parts], []), True, path)
        print(f'{path}: the same')
    special()
    first = None
    for n in range(o.rounds):
        rng = random.Random(o.seed * 1000003 + n)
        elsewhere = beside(first, rng) if first and rng.random() < 0.3 else None
        make = Maker(rng, elsewhere and elsewhere.known).make(elsewhere)
        try:
            a = compare(make, rng.random() < 0.95, f'round {n}')
            if n % 10 == 0:
                damaged(rng, make)
        except BaseException:
            print(f'--- round {n}, seed {o.seed}')
            raise
        if len(a.pieces) == 1 and a.functions and rng.random() < 0.3:
            first = a
    print(', '.join(f'{v} {k}' for k, v in counts.items()), f'in {time.time() - started:.0f} s; all the same')


if __name__ == '__main__':
    main()
