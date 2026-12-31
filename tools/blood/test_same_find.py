#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""test_same_find.py - does find.blood find the same functions and switches as tools/analyze.py?

  python test_same_find.py <RecompArch folder> <recomparch-lift program> [--rounds 200] [--seed 1] [--object FILE.o ...]
  python test_same_find.py --help

Each round makes a program of random code full of what the finder looks for: frames, calls, tail calls, switches with every
way to name and limit a table, spilled table addresses, tables without a readable jump, data after a call, pointers in data
and code, padding; one to three code sections. Compared: every function, its switches and cases, and the progress lines.
--object: also PowerPC object files (compiled code, no game's). Stops at the first difference and prints it.
"""
import argparse
import os
import random
import struct
import sys
import time

ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument('repo')
ap.add_argument('exe')
ap.add_argument('--rounds', type=int, default=200)
ap.add_argument('--seed', type=int, default=1)
ap.add_argument('--object', action='append', default=[])
o = ap.parse_args()
sys.path.insert(0, os.path.join(os.path.abspath(o.repo), 'tools'))
os.environ['RECOMP_BLOOD_EXE'], os.environ['RECOMP_BLOOD'] = os.path.abspath(o.exe), '1'
import analyze               # noqa: E402
import blood_find            # noqa: E402
from dol import Section      # noqa: E402
blood_find.SMALLEST = 0

BLR, BCTR, NOP, RFI, MFLR0 = 0x4E800020, 0x4E800420, 0x60000000, 0x4C000064, 0x7C0802A6
D = lambda op, t, a, i: op << 26 | t << 21 | a << 16 | i & 0xFFFF
X = lambda t, a, b, xo, rc=0: 31 << 26 | t << 21 | a << 16 | b << 11 | xo << 1 | rc
MTCTR = lambda r: 0x7C0903A6 | r << 21
B = lambda off, link=0: 18 << 26 | off & 0x03FFFFFC | link
BC = lambda bo, off, link=0: 16 << 26 | bo << 21 | 2 << 16 | off & 0xFFFC | link


class Program:
    """What the analysis asks of a program (dol.Dol's part)."""

    def __init__(self, text, data, entry, mixed=()):
        self.text, self.data, self.entry = text, data, entry
        self.sections = [*text, *data]

    def section_at(self, a):
        return next((s for s in self.sections if s.addr <= a < s.end), None)

    def read32(self, a):
        s = self.section_at(a)
        return None if s is None else struct.unpack_from('>I', s.data, a - s.addr)[0]

    def words(self, s):
        return struct.unpack_from(f'>{s.size // 4}I', s.data, 0)


def random_program(rng):
    code_at = [0x80003100]
    sizes = [4 * rng.choice((3, 30, 200, 700) if rng.random() < .98 else (17000,)) for _ in range(rng.choice((1, 1, 2, 3)))]
    for n in sizes[:-1]:
        code_at.append(code_at[-1] + n + rng.choice((0, 0, 32, 0x20000)))
    data_at = code_at[-1] + sizes[-1] + 0x40
    data = []   # (words; the tables of the switches first)
    words_of = [[] for _ in sizes]
    far = lambda: rng.choice(code_at) + 4 * rng.randrange(max(sizes) // 4)
    pointers = []   # places to name from data
    r = lambda: rng.choice((0, 3, 4, 5, 6, 11, 12, 27, 29, 30, 31))

    def put_table(entries):
        at = data_at + 4 * len(data)
        data.extend(entries)
        if rng.random() < .5:
            data.append(rng.choice((0, 0x3F800000, 0x12345678)))
        return at

    def quiet():
        k = rng.randrange(20, 27)
        return rng.choice((D(14, k, k, 4), D(32, k, 28, 8), X(k, k, 21, 266), NOP, D(36, k, 1, 0x60), 63 << 26 | 1 << 21 | 2 << 11 | 72 << 1))

    def constant(reg, value, words):
        """A register made to hold value, one of many ways; more words may come between."""
        gap = lambda: [quiet() for _ in range(rng.choice((0, 0, 1, 3)))]
        high, low = value + 0x8000 >> 16 & 0xFFFF, value & 0xFFFF
        via = rng.choice((reg, reg, 9, 10))
        way = rng.randrange(8)
        if way < 4:
            words += [D(15, via, 0, high)] + gap() + [D(14, reg, via, low)]
        elif way == 4:
            words += [D(15, via, 0, value >> 16)] + gap() + [D(24, via, reg, low)]
        elif way == 5:
            words += [D(15, 7, 0, high)] + gap() + [D(14, 7, 7, low)] + gap() + [X(7, reg, 7, 444)]
        elif way == 6:
            words += [D(15, 8, 0, high), D(14, 8, 8, low - 0x40), D(14, reg, 8, 0x40)]
        else:       # through the stack: more than one value may be stored there
            slot = rng.choice((8, 12))
            words += [D(15, 7, 0, high), D(14, 7, 7, low), D(36, 7, 1, slot)] + gap()
            if rng.random() < .4:
                words += [D(15, 8, 0, 0x8012), D(36, 8, 1, slot)]
            words += [D(32, reg, 1, slot)]

    def switch(here, words, start):
        """An indexed jump and its table; anything about it may be missing or odd."""
        base, index, target = rng.choice((3, 4, 5, 30, 31)), rng.choice((0, 6, 11)), rng.choice((0, 12))
        n = rng.choice((1, 2, 3, 4, 5, 9))
        span = rng.choice((8, 30, 60))
        cases = [start + 4 * rng.randrange(1, span) for _ in range(n)]
        if rng.random() < .1:
            cases[rng.randrange(n)] = rng.choice((start, far(), 0, start + 0x10000, start + 0x10004, start + 2))
        table = put_table(cases)
        steps = []
        limit = [D(10, 0, index, rng.choice((n - 1, n - 1, n - 1, n, 0, 5000)))] if rng.random() < .75 else [D(11, 0, index, n - 1)] * (rng.random() < .3)
        if limit and rng.random() < .8:
            limit.append(BC(12, 4 * rng.randrange(4, 30)))
        address = []
        kind = rng.randrange(6)
        add = rng.choice((0, 0, 8, -4))
        constant(base, table - (add if kind == 5 else 0), address)
        if rng.random() < .1:
            address = address[:-1]
        if rng.random() < .15:
            address.insert(rng.randrange(len(address) + 1), rng.choice((B(4 * rng.randrange(2, 90), 1), BCTR | 1, D(32, base, 3, 4), X(base, 3, 4, 266), D(14, base, base, 4))))
        far_off = [quiet() for _ in range(rng.choice((0, 0, 0, 2, 13, 14, 15, 20, 21, 22, 23, 24)))]
        steps = limit + address + far_off if rng.random() < .5 else address + far_off + limit
        shift = [0x54000000 | index << 21 | index << 16 | 2 << 11 | 29 << 1]
        if kind == 5:   # add, then a load with a displacement
            load = [X(target, base, index, 266) if rng.random() < .5 else X(target, index, base, 266)] + [quiet() for _ in range(rng.choice((0, 1)))] + [D(32, target, target, add)]
        else:
            load = [X(target, base, index, 23) if kind < 4 else X(target, index, base, 23)]
        near = [quiet() for _ in range(rng.choice((0, 0, 0, 1, 12, 13, 14, 15)))]
        words += steps + shift + load + near + [MTCTR(target)] + [quiet()] * rng.choice((0, 0, 1)) + [BCTR if rng.random() < .95 else 0x4D820420]

    def scene(start):
        """One quiet function around one rule, at its exact limits; the words before its end."""
        g = lambda n: [quiet() for _ in range(n)]
        k = rng.randrange(11)
        near = start + 4 * rng.randrange(1, 9)
        jump = lambda base, t=0: [X(t, base, 11, 23), MTCTR(t), BCTR]
        lisaddi = lambda reg, v: [D(15, reg, 0, v + 0x8000 >> 16 & 0xFFFF), D(14, reg, reg, v)]
        frame = [D(37, 1, 1, -32)]
        if k == 0:      # how far a case may lie from the start
            t = put_table([near, near, near, start + rng.choice((0xFFFC, 0x10000, 0x10004)), near])
            return frame + lisaddi(4, t) + jump(4)
        if k == 1:      # several stores to one slot: the right table is any of them; or-ed and moved constants; calls between
            t = put_table([near, near + 4, near])
            other = [0x80120000 + 8 * i for i in range(rng.choice((0, 1, 2, 6, 7, 8, 9)))]
            values = other + [t]
            rng.shuffle(values)
            out = list(frame)
            for v in values:
                out += lisaddi(7, v) + [D(36, 7, 1, 8)]
            return out + [D(32, 4, 1, 8)] + g(rng.choice((0, 25))) + jump(4)
        if k == 2:      # a register written more than once, a call between its writes and the jump
            t = put_table([near, near + 4, near])
            reg = rng.choice((0, 2, 3, 11, 12, 13, 14, 31))
            call = [B(0x100, 1)] if rng.random() < .6 else []
            unknown = [D(32, reg, 3, 4)] if rng.random() < .5 else []
            first = lisaddi(reg, t) if reg else [D(15, 3, 0, t + 0x8000 >> 16), D(14, 0, 3, t)]
            return frame + first + (call + unknown if rng.random() < .5 else unknown + call) + g(25) + jump(reg if reg != 0 else 5)
        if k == 3:      # searching back for a constant: what stops it, and what doesn't (two cases: only this search takes them)
            t = put_table([near, near + 4, 0])
            odd = rng.choice(([X(4, 3, 5, 235)], [X(4, 3, 5, 235, 0) | 0x400], [X(4, 3, 5, 40)], [X(5, 4, 6, 151)], [X(5, 4, 6, 0)], [X(5, 4, 6, 28)], [X(4, 9, 9, 23)],
                              [X(4, 9, 9, 87)], [D(40, 4, 3, 0)], [D(28, 5, 4, 0)], [D(36, 5, 4, 0)]))
            made = lisaddi(4, t) if rng.random() < .6 else [D(15, 9, 0, t >> 16), D(14, 9, 9, t >> 1 & 0x3FF8), D(24, 9, 4, t & 0xFFFF)]
            return frame + made + odd + g(24) + jump(4, 4)
        if k == 4:      # an add with the overflow bit, a second write of the register, an index named by its table twice
            t = put_table([near, near + 4, near])
            return frame + lisaddi(4, t) + [rng.choice((X(5, 4, 11, 266), X(5, 4, 11, 266) | 0x400)), D(32, 0, 5, 0), MTCTR(0), BCTR]
        if k == 5:      # half an address left in a register that something else has written since
            v = rng.choice(pointers)
            clobber = rng.choice(([], [D(32, 5, 3, 0)], [X(5, 6, 5, 444)], [X(6, 5, 6, 444)], [D(36, 5, 3, 0)]))
            return frame + [D(15, 5, 0, v + 0x8000 >> 16)] + clobber + [D(14, 6, 5, v)]
        if k == 6:      # "bl to the next word", and pairs next to each other
            n = rng.choice((0, 1, 2))
            return frame + [B(4 * n + 4, 1)] + [BLR] * n + [MFLR0 | 3 << 21] + ([B(8, 1), B(-8, 1), MFLR0 | 4 << 21] if rng.random() < .5 else [])
        if k == 7:      # an indexed jump whose table address can't be told, before the end of a data run
            return frame + [D(32, 4, 3, 0)] + jump(4)
        if k == 8:      # the last word calls the next one, which is padding
            return frame + [B(4, 1), 0, 0]
        if k == 9:      # a kept register with many values, the last one unknown: the right one is among the nearest eight, or not
            t = put_table([near, near + 4, near])
            others = [lisaddi(30, 0x80120000 + 0x10010 * i) for i in range(rng.choice((0, 1, 2, 3, 4, 5)))]
            return frame + lisaddi(30, t) + sum(others, []) + [D(32, 30, 3, 4)] + g(25) + jump(30)
        data.extend([start + 4 * rng.randrange(1, 12) for _ in range(rng.choice((2, 3, 4)))])
        return frame + [D(32, 4, 3, 0)] + jump(4) + g(12)

    for section, size in enumerate(sizes):
        words, count = words_of[section], size // 4
        while len(words) < count:
            start = code_at[section] + 4 * len(words)
            pointers.append(start)
            if rng.random() < .3:
                words += scene(start) + [quiet() for _ in range(rng.choice((0, 9)))] + [D(14, 1, 1, 32), BLR]
                continue
            body, frame = [], rng.random()
            if frame < .3:
                body += [D(37, 1, 1, -32), MFLR0]
            elif frame < .55:
                body += [MFLR0] + [quiet() for _ in range(rng.choice((0, 1, 3, 4, 5, 6)))] + [rng.choice((D(37, 1, 1, -32), D(37, 1, 1, 32), X(1, 1, 12, 183)))]
            for _ in range(rng.choice((0, 1, 2, 4, 8))):
                k = rng.randrange(14)
                here = start + 4 * len(body)
                if k == 0:
                    switch(here, body, start)
                elif k == 1:
                    body.append(B(far() - here, 1))
                elif k == 2:
                    body.append(B(rng.choice((far() - here, 4 * rng.randrange(1, 12))), 0))
                elif k == 3:
                    body.append(BC(rng.choice((12, 4, 16, 20)), 4 * rng.randrange(-8, 40), rng.random() < .1))
                elif k == 4:      # a call over data
                    n = rng.choice((0, 1, 2, 5, 255, 256)) if rng.random() < .3 else rng.choice((1, 2, 3))
                    body += [B(4 * n + 4, 1)] + [rng.choice((0, BLR, far(), B(4 * rng.randrange(1, 9)), 0x41424344)) for _ in range(n)]
                    body.append(MFLR0 | rng.choice((0, 3, 12, 31)) << 21)
                elif k == 5:      # an address made in code
                    constant(rng.choice((3, 4, 5)), rng.choice((rng.choice(pointers), far(), far() + 2)), body)
                elif k == 6:
                    body += [rng.choice((RFI, BLR, BLR | 1, 0x4D820020, BCTR, 0))] + [NOP] * rng.choice((0, 0, 1, 3))
                elif k == 7:
                    body += [D(14, 1, 1, 32)]
                elif k == 8:
                    body.append(rng.getrandbits(32))
                elif k == 9:
                    body.append(X(r(), r(), r(), rng.choice((23, 87, 279, 266, 40, 235, 151, 0, 32, 444, 28, 24, 922, 467, 339, 1014))))
                else:
                    body += [quiet() for _ in range(rng.randrange(1, 6))]
            tail = rng.randrange(12)
            if frame < .55 and tail < 9:
                body += [D(14, 1, 1, 32)]
            here = start + 4 * len(body)
            body += {0: [B(far() - here)], 1: [B(far() - here), BLR], 2: [], 3: [RFI, NOP, NOP], 4: [B(8), quiet()], 5: [BLR, 0, 0], 6: [B(far() - here, 1)]}.get(tail, [BLR])
            words += body
        del words[count:]
    for _ in range(rng.choice((0, 3, 30))):
        data.append(rng.choice((rng.choice(pointers), rng.choice(pointers), far(), far() + 1, rng.getrandbits(32), 0)))
    if rng.random() < .3:     # a table nobody names
        s = rng.choice(pointers)
        data += [s + 4 * rng.randrange(1, 20) for _ in range(rng.choice((2, 3, 4, 8)))]
    text = [Section('text', i, 0, a, struct.pack(f'>{len(w)}I', *w)) for i, (a, w) in enumerate(zip(code_at, words_of))]
    split = rng.randrange(len(data) + 1)
    raw = struct.pack(f'>{len(data)}I', *data)
    sections = [Section('data', 9, 0, data_at, raw[:4 * split]), Section('data', 10, 0, data_at + 4 * split, raw[4 * split:] + b'xyz'[:rng.choice((0, 0, 0, 3))])]
    if len(text) > 1 and rng.random() < .15:
        text.reverse()
    entry = rng.choice((code_at[0], far(), 0x81000000, 0))
    return Program(text, [s for s in sections if s.size], entry), {rng.choice((far(), rng.choice(pointers), far() + 2, 0x100)) for _ in range(rng.choice((0, 0, 3)))}


def object_program(path):
    """The code and data of a PowerPC object file, as they stand (nothing is linked)."""
    d = open(path, 'rb').read()
    shoff, = struct.unpack_from('>I', d, 0x20)
    num, _ = struct.unpack_from('>2H', d, 0x30)
    base, text, data = 0x80003100, [], []
    for i in range(num):
        s = struct.unpack_from('>10I', d, shoff + 40 * i)
        if s[1] == 1 and s[2] & 2 and s[5] >= 4:
            (text if s[2] & 4 else data).append(Section('text' if s[2] & 4 else 'data', i, 0, base, d[s[4]:s[4] + (s[5] & ~3)]))
            base += (s[5] + 31) & ~31
    return Program(text, data, text[0].addr), set()


def compare(program, seeds, what):
    """(functions, switches, seconds of Python, of Blood); None when both fail."""
    want_lines, got_lines, stuck = [], [], []
    t = time.perf_counter()
    try:
        want = analyze.find_functions(program, sorted(seeds), want_lines.append)[1]
    except (struct.error, KeyError):
        want = None
    python = time.perf_counter() - t
    t = time.perf_counter()
    if want is None:
        sys.stderr = open(os.devnull, 'w')
    got = blood_find.find(program, seeds, analyze.AnalysedFunction, lambda k, *n: got_lines.append(analyze.PROGRESS[k] % n), stuck.extend)
    sys.stderr = sys.__stderr__
    blood = time.perf_counter() - t
    if (want is None) != (got is None):
        sys.exit(f'{what}: only {"Blood" if want is None else "Python"} finds functions')
    if want is None:
        return None
    analyze.log_unfinished(stuck, got_lines.append)
    a, b = [f.to_json() for f in want], [f.to_json() for f in got]
    for x, y in zip(a, b):
        if x != y:
            sys.exit(f'{what}: functions differ\n python {hexed(x)}\n blood  {hexed(y)}\n{want_lines}\n{got_lines}')
    if len(a) != len(b) or want_lines != got_lines:
        sys.exit(f'{what}: {len(a)} and {len(b)} functions\n{want_lines}\n{got_lines}')
    return len(a), sum(len(f.switch_tables) for f in want), python, blood, want_lines


def hexed(f):
    return f'{f["start"]:08X}-{f["end"]:08X} ' + ' '.join(f'{int(a):08X}:{" ".join("%X" % t for t in v)}' for a, v in f.get('jt', {}).items())


functions = switches = refused = orphans = 0
for k in range(o.rounds):
    done = compare(*random_program(random.Random(o.seed + k)), f'seed {o.seed + k}')
    if done is None:
        refused += 1
        continue
    functions, switches, orphans = functions + done[0], switches + done[1], orphans + done[4][0].startswith('switch')
print(f'random: {o.rounds} programs, {functions:,} functions and {switches:,} switches the same, {orphans} programs with tables found by themselves; {refused} refused by both')
for path in o.object:
    c, s, py, bl, _ = compare(*object_program(path), path)
    print(f'{os.path.basename(path)}: {c:,} functions, {s:,} switches the same; Python {py:.2f} s, Blood {bl:.2f} s with its files')
