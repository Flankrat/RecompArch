#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""test_same_ps3.py - do tools/blood/ps3 and tools/ps3/ppu_translate.py find the same functions of a PlayStation 3
program and write the same C++?

  python test_same_ps3.py <RecompArch folder> <recomparch-lift program> [--rounds 200] [--seed 1] [--object FILE.o ...]
  python test_same_ps3.py --help

First whether ps3/tables.blood is up to date. Each round makes a random program: every instruction, calls, shared
endings, chains of functions, jump tables of every shape with any part odd, constants among the code, code nobody names,
several ranges and segments, limits on shared code and length; and spoils a job file. --object: also 64-bit PowerPC
object files (compiled code, no game's). Stops at the first difference and prints it.
"""
import argparse
import contextlib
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
ap.add_argument('--object', action='append', default=[])
o = ap.parse_args()
REPO, EXE = os.path.abspath(o.repo), os.path.abspath(o.exe)
sys.path[:0] = [os.path.join(REPO, 'tools', 'ps3'), os.path.join(REPO, 'tools'), os.path.join(REPO, 'tools', 'blood', 'ps3')]
os.environ['RECOMP_BLOOD_EXE'], os.environ['RECOMP_BLOOD'] = EXE, '1'
import blood_ps3                    # noqa: E402
import blood_run                    # noqa: E402
import gen_tables                   # noqa: E402
import ppu_isa as isa               # noqa: E402
import ppu_translate as ppu         # noqa: E402
import ps3_program                  # noqa: E402

with open(os.path.join(REPO, 'tools', 'blood', 'ps3', 'tables.blood'), encoding='utf-8') as f:
    if f.read() != gen_tables.generate(isa):
        sys.exit('tables.blood is out of date: run tools/blood/ps3/gen_tables.py')

ENTRIES = [(primary, *e) for primary, entries in isa._TABLE.items() for e in entries]
BLR, NOP, BCTR, MTCTR = 0x4E800020, 0x60000000, 0x4E800420, 0x7C0903A6
D = lambda op, t, a, i: op << 26 | t << 21 | a << 16 | i & 0xFFFF
X = lambda t, a, b, xo, rc=0: 31 << 26 | t << 21 | a << 16 | b << 11 | xo << 1 | rc
B = lambda off, link=0: 0x48000000 | off & 0x3FFFFFC | link
BC = lambda bo, off, link=0: 0x40000000 | bo << 21 | 2 << 16 | off & 0xFFFC | link
last_job = [b'']
_start = blood_run.start


def start(what, data):
    last_job[0] = data
    return _start(what, data)


blood_run.start = start


def any_word(rng):
    primary, mask, value, _, _ = rng.choice(ENTRIES)
    return primary << 26 | rng.getrandbits(26) & ~mask & 0x3FFFFFF | value


def random_program(rng):
    base = rng.choice((0x10000, 0x10000, 0x10200, 0x100, 0xFFFE0000))
    size = rng.choice((4, 20, 100, 300, 800))
    data_at = base + 4 * size + rng.choice((0x1000, 0x10000)) if base < 0x80000000 else 0x20000
    toc = data_at + 0x8000
    words, data, starts, tables = [], [], [], []
    quiet = lambda: rng.choice((D(14, 20, 20, 4), D(32, 21, 1, 8), D(36, 22, 1, 8), NOP, X(23, 24, 24, 444), X(25, 26, 26, 266), D(11, 0, 5, 3), D(33, 27, 28, 4)))
    pc = lambda: base + 4 * len(words)
    far = lambda: base + 4 * rng.randrange(size) if rng.random() < .5 or not starts else rng.choice(starts)

    def any_quiet():
        while True:
            w = any_word(rng)
            if isa.decode(w) not in ('b', 'bc', 'bclr', 'bcctr'):
                return w

    def constant(reg, value):
        """A register made to hold a value, one of many ways."""
        k = rng.randrange(9)
        high, low = value + 0x8000 >> 16 & 0xFFFF, value & 0xFFFF
        gap = [quiet() for _ in range(rng.choice((0, 0, 1, 2)))]
        if k == 0:
            return [D(15, reg, 0, high), *gap, D(14, reg, reg, low)]
        if k == 1:
            return [D(15, 7, 0, value >> 16), *gap, D(24, 7, reg, low)]
        if k == 2:
            return [D(14, reg, 0, low), *gap, D(25, reg, reg, high)]
        if k == 3:      # from register 2
            return [D(15, reg, 2, value - toc + 0x8000 >> 16), *gap, D(14, reg, reg, value - toc)]
        data.extend([value] if k < 7 else [0, value])
        at = data_at + 4 * (len(data) - (1 if k < 7 else 2))
        if k < 6:
            return [D(32, reg, 2, at - toc), *gap]
        if k == 6:
            return [D(15, 8, 0, at + 0x8000 >> 16), D(32, 9, 8, at), X(9, reg, 9, 444), *gap]
        return [D(58, reg, 2, at - toc & ~3 | rng.choice((0, 0, 0, 2)))] if at % 4 == 0 else [NOP]

    def switch():
        """A jump through a table, any part of it perhaps odd."""
        n = rng.choice((1, 2, 3, 5, 9))
        cases = [pc() + 4 * rng.randrange(8, 40) for _ in range(n)]
        if rng.random() < .15:
            cases[rng.randrange(n)] = rng.choice((far(), 0, pc() + 2, base + 4 * size))
        at = data_at + 4 * len(data)
        plus = rng.choice((at, at, 0, base, cases[0]))
        data.extend(c - plus & 0xFFFFFFFF for c in cases)
        tables.append(at)
        if rng.random() < .1:
            at = rng.choice((at + 4 * n, data_at + 0x4000, 0x4000, base))
        limit = [D(10, 0, 5, rng.choice((n - 1, n - 1, n - 1, n, n - 2, 5000)))] if rng.random() < .8 else []
        words.extend(limit + [BC(12, 4 * rng.randrange(5, 20))] * bool(limit) + [quiet() for _ in range(rng.choice((0, 0, 3, 33, 38)))])
        base_reg = rng.choice((10, 10, 10, 1, 13, 14, 29))
        words.extend(constant(base_reg, at))
        if rng.random() < .25:
            words.append(rng.choice((B(4 * rng.randrange(3, 9), 1), B(4 * rng.randrange(3, 9), 1), BC(20, 4, 1), D(46, base_reg + rng.choice((-1, 0, 1)), 1, 0), any_quiet(), 0)))
        load = rng.choice((341, 23))
        words.append(X(11, base_reg, 6, load) if rng.random() < .5 else X(11, 6, base_reg, load))
        for _ in range(rng.choice((0, 0, 1, 1, 4, 5, 6))):
            words.append(rng.choice((X(11, 11, 0, 986), 0x78000020 | 11 << 21 | 11 << 16, X(11, 11, 11, 444), 0x78000022 | 11 << 21 | 11 << 16)))
        if plus or rng.random() < .1:
            words.extend(constant(12, plus))
            words.append(X(11, 11, 12, 266) if rng.random() < .5 else X(11, 12, 11, 266))
        if rng.random() < .1:
            words.append(any_quiet())
        words.extend(quiet() for _ in range(rng.choice((0, 0, 0, 2, 298, 299, 300) if rng.random() < .2 else (0, 1))))
        words.append(MTCTR | 11 << 21)
        words.append(BCTR if rng.random() < .9 else 0x4D820420)

    while len(words) < size:
        if rng.random() < .1:       # a lone jump, and behind it code that leads there: neither is named
            words.extend((B(far() - pc()), quiet(), B(-8)))
        starts.append(pc())
        for _ in range(rng.choice((0, 1, 2, 4, 8))):
            k = rng.randrange(16)
            if k == 0:
                switch()
            elif k < 3:
                words.append(B(far() - pc(), 1))
            elif k < 5:
                words.append(BC(rng.choice((12, 4, 16, 20, 18)), 4 * rng.randrange(-8, 20), rng.random() < .15))
            elif k == 5:
                words.append(BC(rng.choice((12, 20)), far() - pc() if rng.random() < .5 else 4, 1))
            elif k == 6:
                words.append(rng.choice((B(4 * rng.randrange(-6, 12)), B(far() - pc()), B(4, 1), B(rng.choice((base, 0x100)), 2), B(far(), 3))))
            elif k == 7:
                words.append(rng.choice((0x4D820020, 0x4E800021, 0x4D820021, 0x4E800421, 0x4D820421, 0x44000002, 0x7FE00008, 0x0FE00000, 0x7C400008, BCTR, 0x7C0802A6)))
            elif k == 8:
                words.append(rng.choice((0, 1, 0x3F800000, 0x40490FDB, rng.getrandbits(32))))
            elif k < 12:
                words.extend(any_quiet() for _ in range(rng.randrange(1, 5)))
            else:
                words.extend(quiet() for _ in range(rng.randrange(1, 6)))
        k = rng.randrange(12)
        words.extend({0: [B(far() - pc())], 1: [], 2: [B(-8)], 3: [BCTR], 4: [BLR, 0, NOP], 5: [BLR, 0x3F800000, 0x40490FDB, 0x3F000000]}.get(k, [BLR]))
    del words[size:]
    text = struct.pack(f'>{len(words)}I', *words)
    raw = struct.pack(f'>{len(data)}I', *data)
    end = base + len(text)
    segments = [ps3_program.Segment(base, text, len(text) + rng.choice((0, 0, 64)), True, False),
                ps3_program.Segment(data_at, raw[:len(raw) - rng.choice((0, 0, 0, 2))], len(raw) + 64, False, True)]
    if rng.random() < .2:
        segments.reverse()
    code = [(base, end)]
    if rng.random() < .4 and size > 8:      # a gap in the middle, or two ranges side by side
        a = base + 4 * rng.randrange(1, size - 1)
        code = [(base, a), (min(end, a + 4 * rng.choice((0, 1, 5))), end)]
    if rng.random() < .1:                   # code that the file doesn't hold
        code[-1] = (code[-1][0], end + 16)
    named = {a: rng.choice((toc, toc, toc, 0, toc + 0x100)) for a in rng.sample(starts, min(len(starts), rng.choice((0, 1, 3, 30))))}
    if rng.random() < .2:
        named[rng.choice((data_at, end + 4, base + 2))] = toc
    module = rng.random() < .3
    program = ps3_program.Program(0 if module else rng.choice((base, base, far())), rng.choice((toc, toc, 0)), segments, code, named, [], module)
    more = [rng.choice((far(), base + 4 * rng.randrange(size) + rng.choice((0, 0, 2)), 0x44)) for _ in range(rng.choice((0, 0, 0, 3)))]
    return program, more


def object_program(path):
    """The code and data of a 64-bit PowerPC object file, as they stand (nothing is linked)."""
    with open(path, 'rb') as f:
        d = f.read()
    shoff, = struct.unpack_from('>Q', d, 40)
    n, = struct.unpack_from('>H', d, 60)
    sections = [struct.unpack_from('>IIQQQQIIQQ', d, shoff + 64 * i) for i in range(n)]
    base, segments, functions, place, code = 0x10000, [], {}, {}, []
    for i, s in enumerate(sections):
        if s[1] == 1 and s[2] & 2 and s[5]:
            place[i] = base
            segments.append(ps3_program.Segment(base, d[s[4]:s[4] + s[5]], s[5], bool(s[2] & 4), not s[2] & 4))
            if s[2] & 4:
                code.append((base, base + (s[5] & ~3)))
            base += (s[5] + 63) & ~15
    for s in sections:
        if s[1] == 2:
            for a in range(s[4], s[4] + s[5], 24):
                _, info, _, section, v, _ = struct.unpack_from('>IBBHQQ', d, a)
                if info & 15 == 2 and section in place:
                    functions[place[section] + v] = 0x8000
    return ps3_program.Program(min(functions), 0x8000, segments, code, functions, [], False), ()


totals = dict.fromkeys(('programs', 'functions', 'instructions', 'jump_tables', 'jumps_not_understood', 'from_gaps', 'not_instructions'), 0)


def compare(program, more, what, per_file=500, gaps=True):
    t = time.perf_counter()
    want = ppu.functions(program, per_file, gaps, more)
    python = time.perf_counter() - t
    t = time.perf_counter()
    got = ppu.functions_by_blood(program, per_file, gaps, more)
    blood = time.perf_counter() - t
    if got is None:
        sys.exit(f'{what}: Blood found nothing')
    if want[1:] != got[1:] or ppu.summary(want[0]) != ppu.summary(got[0]):
        sys.exit(f'{what}: {ppu.different(want, got)}')
    if any(v != a for v, a in zip((got[0].kept, got[0].tables), (want[0].kept, want[0].tables))):
        sys.exit(f'{what}: the Finder behind the result is another one')
    totals['programs'] += 1
    for name, v in ppu.summary(want[0]).items():
        if name in totals:
            totals[name] += v
    return python, blood


def spoil(rng, folder):
    """A cut off or changed job is refused, or done like any other: never a hang, and no result with an error."""
    data = bytearray(last_job[0])
    cut = rng.random() < .6
    if cut:
        del data[rng.randrange(len(data) // 4) * 4 + rng.choice((0, 0, 1, 2, 3)):]
    else:
        for _ in range(rng.choice((1, 3))):
            data[rng.choice((rng.randrange(min(len(data), 64)), rng.randrange(len(data)), len(data) - 1 - rng.randrange(20)))] = rng.choice((0, 0xFF, 0x80, rng.randrange(256)))
    job, result = os.path.join(folder, 'job'), os.path.join(folder, 'result')
    with open(job, 'wb') as f:
        f.write(data)
    if os.path.exists(result):
        os.remove(result)
    run = subprocess.run([EXE, 'ps3', job, result], capture_output=True, timeout=120)
    if (run.returncode == 0) != os.path.exists(result) or cut and run.returncode == 0:
        sys.exit(f'a spoiled job: exit code {run.returncode}, a result: {os.path.exists(result)}')
    return run.returncode != 0


def cut_results(rng, program):
    """A cut off or lengthened result is not used."""
    result = _start('ps3', last_job[0])
    for data in (result[:rng.randrange(len(result))], result[:-1], result + bytes(4), b'', bytes(40)):
        blood_run.start = lambda what, job: data
        with contextlib.redirect_stderr(io.StringIO()):
            if ppu.functions_by_blood(program, 500, True, ()) is not None:
                sys.exit('a damaged result was used')
    blood_run.start = start


refused = 0
with tempfile.TemporaryDirectory() as temp:
    for k in range(o.rounds):
        rng = random.Random(o.seed + k)
        for turn in range(4):
            ppu.MOST_COPIES, ppu.LONGEST = rng.choice((4, 4, 1, 0)), rng.choice((60000, 60000, 60000, 7))
            program, more = random_program(rng)
            compare(program, more, f'seed {o.seed + k}, program {turn}', rng.choice((1, 3, 500)), rng.random() < .9)
        refused += spoil(rng, temp)
        if k % 20 == 0:
            cut_results(rng, program)
ppu.MOST_COPIES, ppu.LONGEST = 4, 60000
# every instruction, one after the other
rng = random.Random(o.seed)
words = [p << 26 | rng.getrandbits(26) & ~m & 0x3FFFFFF | v for p, m, v, _, _ in ENTRIES * 3] + [rng.getrandbits(32) for _ in range(500)] + [BLR]
text = struct.pack(f'>{len(words)}I', *words)
compare(ps3_program.Program(0x10000, 0, [ps3_program.Segment(0x10000, text, len(text), True, False)], [(0x10000, 0x10000 + len(text))],
                            {0x10000 + 4 * k: 0 for k in range(0, len(words), 5)}, [], False), (), 'every instruction')
# a table's address in a register before a call: which of them the call leaves alone
for reg in (1, 13, 14):
    words = [D(15, reg, 0, 2), B(0x24, 1), X(11, reg, 6, 23), MTCTR | 11 << 21, BCTR, NOP, BLR, NOP, BLR, NOP, BLR]
    text, table = struct.pack(f'>{len(words)}I', *words), struct.pack('>2I', 0x10014, 0x1001C)
    compare(ps3_program.Program(0x10000, 0, [ps3_program.Segment(0x10000, text, len(text), True, False), ps3_program.Segment(0x20000, table, 8, False, True)],
                                [(0x10000, 0x10000 + len(text))], {0x10000: 0}, [], False), (), f'a table in register {reg}')
print(', '.join(f'{v:,} {k.replace("_", " ")}' for k, v in totals.items()) + f' the same; {refused} of {o.rounds} spoiled jobs refused, none did harm')
# what Python has to do
part = ps3_program.Segment(0x10000, bytes(64), 64, True, False)
for code in ([(0x10002, 0x10012)], [(0x10000, 0x10010), (0x1000C, 0x10020)], [(0x10010, 0x10020), (0x10000, 0x10008)], [(0xFFFFFF00, 1 << 32)]):
    if ppu.functions_by_blood(ps3_program.Program(0x10000, 0, [part], code, {}, [], False), 500, True, ()) is not None:
        sys.exit(f'code at {code} was not left to Python')
for path in o.object:
    python, blood = compare(*object_program(path), path)
    print(f'{os.path.basename(path)}: the same; Python {python:.2f} s, Blood {blood:.2f} s with its files')
