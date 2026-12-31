#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""test_same_library.py - does library.blood say the same of every function as native_layers.py, sdk_find.py and sdk_libs.py?

  python test_same_library.py <RecompArch folder> <recomparch-lift program> [--rounds 100] [--seed 1]
  python test_same_library.py --help

Each round makes a program of random functions that call, branch to, run into and point at each other, with tables of pointers in its
data. Compared: the addresses every function makes, who refers to it (in the same order), its fingerprint, and which of a random set of
shapes it has: shapes taken from the program's own functions, some of them changed a little.
"""
import argparse
import os
import random
import struct
import sys
import types

ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument('repo')
ap.add_argument('exe')
ap.add_argument('--rounds', type=int, default=100)
ap.add_argument('--seed', type=int, default=1)
o = ap.parse_args()
sys.path.insert(0, os.path.join(os.path.abspath(o.repo), 'tools'))
os.environ['RECOMP_BLOOD_EXE'], os.environ['RECOMP_BLOOD'] = os.path.abspath(o.exe), '1'
from recipes import all_games   # noqa: E402
os.environ.setdefault('RECOMP_GAME', all_games()[0])
import blood_library    # noqa: E402
import code_shape       # noqa: E402
import native_layers    # noqa: E402
import sdk_find         # noqa: E402
import sdk_libs         # noqa: E402
from dol import Section     # noqa: E402

D = lambda op, t, a, i: op << 26 | t << 21 | a << 16 | i & 0xFFFF


class Program:
    """What the scripts ask of a program (dol.Dol's part)."""

    def __init__(self, sections, raw):
        self.sections, self.raw, self.entry = sections, raw, 0x80003100
        self.text, self.data = ([s for s in sections if s.kind == k] for k in ('text', 'data'))

    def section_at(self, a):
        return next((s for s in self.sections if s.addr <= a < s.end), None)

    def read32(self, a):
        s = self.section_at(a)
        return None if s is None else struct.unpack_from('>I', s.data, a - s.addr)[0]

    def words_at(self, a, count):
        s = self.section_at(a)
        return None if s is None or a - s.addr + 4 * count > len(s.data) else struct.unpack_from(f'>{count}I', s.data, a - s.addr)


def random_program(rng):
    base, starts, at = 0x80003100, [], 0x80003100
    for _ in range(rng.choice((1, 5, 60))):
        starts.append(at)
        at += 4 * rng.choice((1, 2, 3, 4, 8, 20, 60))
        if rng.random() < .1:
            at += 4 * rng.randrange(1, 4)       # (padding between two)
    ends = [e - 4 * rng.choice((0, 0, 0, 0, 1)) if e - s > 8 else e for s, e in zip(starts, [*starts[1:], at])]
    r = lambda: rng.choice((0, 1, 3, 4, 13, 31))
    near = lambda: rng.choice(starts) + rng.choice((0, 0, 0, 4))
    words = []
    for a in range(base, at, 4):
        k = rng.randrange(12)
        t = near()
        if k == 0:
            w = 18 << 26 | (t - a) & 0x03FFFFFC | rng.randrange(2)
        elif k == 1:
            w = 16 << 26 | 12 << 21 | 2 << 16 | (t - a) & 0xFFFC | rng.randrange(2)
        elif k in (2, 3):
            w = D(15, r(), rng.choice((0, 0, 0, 3)), t + rng.choice((0, 0x8000)) >> 16)
        elif k in (4, 5):
            w = D(rng.choice((14, 24)), r(), r(), t)
        elif k == 6:
            w = rng.choice((0x4E800020, 0x4C000064, 0x60000000, 0x4E800420, 0x48000001 | rng.randrange(1 << 20) << 2))
        elif k == 7:
            w = rng.choice((18 << 26 | t & 0x03FFFFFC | 2, D(rng.randrange(32, 56), r(), r(), rng.getrandbits(16))))
        else:
            w = rng.getrandbits(32)
        words.append(w)
    for s, e in zip(starts, ends):      # how functions end
        if e - s >= 12 and rng.random() < .5:
            tail = rng.choice(([0x4E800020], [0x4E800420, 0x4E800020], [18 << 26 | 8, 0x4E800020], [18 << 26 | 9, 0x4E800020], [0x4C000064, 0x60000000], [18 << 26 | 8], [0x60000000]))
            words[(e - base) // 4 - len(tail):(e - base) // 4] = tail
    if rng.random() < .7 and len(starts) > 3:       # two functions with the same code
        a, b = rng.sample(range(len(starts)), 2)
        n = min(ends[a] - starts[a], ends[b] - starts[b]) // 4
        i, j = (starts[a] - base) // 4, (starts[b] - base) // 4
        words[j:j + n] = words[i:i + n]
        calls = [k for k in range(j, j + n) if words[k] & 0xFC000003 == 0x48000001]
        if calls and rng.random() < .7:         # ... but for a call that is a jump there
            words[rng.choice(calls)] ^= rng.choice((1, 2))
    data = [rng.choice((near(), near(), starts[0], 0, rng.getrandbits(32), near() + 1)) for _ in range(rng.randrange(60))]
    raw = struct.pack(f'>{len(words)}I', *words)
    cut = 4 * rng.randrange(len(words) + 1) if rng.random() < .2 else 0         # (code in two sections that touch)
    texts = [Section('text', 0, 0, base, raw)] if not cut else [Section('text', 0, 0, base, raw[:cut]), Section('text', 1, 0, base + cut, raw[cut:])]
    split = 4 * rng.randrange(len(data) + 1)
    blob = struct.pack(f'>{len(data)}I', *data)
    datas = [Section('data', 8, 0, 0x80400000, blob[:split]), Section('data', 9, 0, 0x80400000 + split, blob[split:] + b'ab'[:rng.choice((0, 0, 2))])]
    program = Program([s for s in texts + datas if s.size], raw + blob)
    return program, [{'start': s, 'end': e} for s, e in zip(starts, ends)]


def random_shapes(rng, program, funcs):
    """[(fewest words, CodeShape)] made from the program's own functions."""
    out = []
    for f in rng.sample(funcs, min(len(funcs), 12)):
        n = (f['end'] - f['start']) // 4 + rng.choice((0, 0, 0, -1, 2))
        words = program.words_at(f['start'], n) if n > 0 else None
        if not words:
            continue
        runs, k = [], 0
        while k < n and len(runs) < 8:
            k += rng.randrange(0, 6)
            last = min(n - 1, k + rng.choice((0, 0, 1, 3)))
            if k < n:
                kind = rng.choice('hsdnxu')
                if words[k] & 0xFC000003 == 0x48000001 and rng.random() < .8:
                    kind, last = rng.choice('bc'), k
                runs.append(f'{k}-{last}{kind}' if last > k else f'{k}{kind}')
            k = last + 1
        shape = code_shape.CodeShape.of(words, ' '.join(runs))
        if rng.random() < .1:
            shape.digest = shape.digest[:-1] + ('0' if shape.digest[-1] != '0' else '1')
        out.append((rng.choice((1, n // 2, n, n + 1)), shape))
    return out


def python_words(program, funcs, a):
    """sdk_find.Game.words."""
    end = next(f['end'] for f in funcs if f['start'] == a)
    return [program.read32(x) for x in range(a, end, 4)]


def python_shapes(program, funcs, builds):
    """sdk_libs._exact's loop."""
    out = []
    for i, f in enumerate(funcs):
        n = (f['end'] - f['start']) // 4
        n -= sdk_libs._ends_in_a_dead_word([program.read32(f['end'] - 4 * back) for back in (3, 2, 1)] if n >= 3 else [])
        out += [(i, b) for b, (lo, c) in enumerate(builds) if lo <= n <= c.words and c.at(program.words_at, f['start'])]
    return out


if any((sdk_find.norm(op << 26 | 0x03E3FFFF) != op << 26 | 0x03E3FFFF) != (op in sdk_find.ADDR_IMM_OPS or op in (16, 18)) for op in range(64)):
    sys.exit('tools/sdk_find.py norm changed: change library.blood too')
functions = uses = shapes = left = callers = 0
for k in range(o.rounds):
    rng = random.Random(o.seed + k)
    program, funcs = random_program(rng)
    words = native_layers._read_words(program)
    loads = {f['start']: native_layers._loads(words, f) for f in funcs}
    want = loads, *native_layers._references(program, funcs, words, loads, {f['start']: i for i, f in enumerate(funcs)})
    got = blood_library.references(program, funcs)
    if got != want or list(got[1]) != list(want[1]):
        what = next((n for n, a, b in zip(('addresses', 'references', 'tables'), got or (0, 0, 0), want) if a != b), 'order')
        sys.exit(f'seed {o.seed + k}: {what} differ\n python {want}\n blood  {got}')
    # (the callers sdk_libs finds through them: those of every function, looked at one by one)
    game = types.SimpleNamespace(funcs=funcs, words=lambda a: python_words(program, funcs, a))
    for target in rng.sample(funcs, min(len(funcs), 6)):
        right = lambda a, seq, t=target['start']: a != t and t in seq
        found = [sdk_libs._calling(game, target['start'], refs, right) for refs in (got[1], None)]
        if found[0] != found[1]:
            sys.exit(f'seed {o.seed + k}: the callers of {target["start"]:08X} differ: {found}')
        callers += len(found[0])
    builds = random_shapes(rng, program, funcs)
    keys, pairs = blood_library.prints(program, funcs, builds) or sys.exit(f'seed {o.seed + k}: no fingerprints')
    for f, key in zip(funcs, keys):
        whole = program.words_at(f['start'], (f['end'] - f['start']) // 4)
        if key != (None if whole is None else sdk_find.code_hash(whole)):
            sys.exit(f'seed {o.seed + k}: the fingerprint of {f["start"]:08X} differs: {key}')
    left += keys.count(None)
    if None not in keys and pairs != python_shapes(program, funcs, builds):
        sys.exit(f'seed {o.seed + k}: shapes differ\n python {python_shapes(program, funcs, builds)}\n blood  {pairs}')
    functions, uses, shapes = functions + len(funcs), uses + sum(map(len, want[1].values())), shapes + len(pairs)
print(f'{o.rounds} programs, {functions:,} functions, {uses:,} references and {shapes:,} shapes the same, {callers:,} callers too; {left} functions left to Python')
