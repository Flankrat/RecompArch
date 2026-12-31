#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""test_same_coverage.py - does coverage.blood count the same as tools/coverage.py?

  python test_same_coverage.py <RecompArch folder> <recomparch-lift program> [--rounds 200] [--seed 1]
  python test_same_coverage.py --help

Each round makes several random programs (counted in one run, as a release's modules are): code in one or more sections, functions that
leave gaps, overlap, are empty or share a start, stack frames made and given back before a bctr, switches, stores to the GPU command
port, words that are no instruction and words known to be data. Then: jobs that were cut off or changed must be refused or give a result
of the right form, and what only Python can count must be left to it.
"""
import argparse
import contextlib
import io
import os
import random
import struct
import sys

ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument('repo')
ap.add_argument('exe')
ap.add_argument('--rounds', type=int, default=200)
ap.add_argument('--seed', type=int, default=1)
o = ap.parse_args()
sys.path.insert(0, os.path.join(os.path.abspath(o.repo), 'tools'))
os.environ['RECOMP_BLOOD_EXE'], os.environ['RECOMP_BLOOD'] = os.path.abspath(o.exe), '1'
import blood_coverage   # noqa: E402
import blood_run        # noqa: E402
import coverage         # noqa: E402

D = lambda op, t, a, i: op << 26 | t << 21 | a << 16 | i & 0xFFFF
REGS = (0, 1, 3, 4, 31)


def random_word(rng):
    k = rng.randrange(16)
    if k < 2:
        return coverage.BCTR
    if k == 2:
        return rng.choice((coverage.BCTRL, coverage.BLRL, 0x4E800020, 0x4E800422))
    if k < 5:       # (a lis of the command port, sometimes nearly)
        return D(rng.choice((15, 15, 15, 14)), rng.choice(REGS), rng.choice((0, 0, 0, 3)), rng.choice((0xCC01, 0xCC01, 0xCC00, 0x4C01)))
    if k < 8:
        return D(rng.randrange(32, 60), rng.choice(REGS), rng.choice(REGS), rng.choice((0x8000, 0x8000, 0x8001, 0)))
    if k == 8:
        return rng.choice((D(37, 1, 1, -32), D(37, 1, 1, -32), D(37, 0, 1, -32), D(36, 1, 1, -32)))
    if k == 9:
        return rng.choice((coverage.MTLR_R0, D(14, 1, 1, 32), 0x7C0803A7, D(14, 1, 3, 32), D(14, 3, 1, 32)))
    if k < 12:
        return 0
    return rng.choice((rng.getrandbits(32), rng.choice((4, 19, 31, 59, 63)) << 26 | rng.getrandbits(26), 0x60000000))


def random_program(rng):
    """(sections, funcs, data) as coverage._scan takes them."""
    base = rng.choice((0x80003100, 0x80003100, 0x90000000, 0x40, 0))
    sections, at = [], base
    for k in range(rng.choice((1, 1, 2, 3))):
        n = rng.choice((0, 1, 7, 60, 200))
        sections.append((f'text{k}', at, b''.join(struct.pack('>I', random_word(rng)) for _ in range(n))))
        at += 4 * n + 4 * rng.choice((0, 0, 1, 30))
    rng.shuffle(sections)       # (a register set in one section still counts in the next)
    funcs, a = [], max(0, base - 4 * rng.choice((0, 0, 3)))
    while a < at + 8:
        size = rng.choice((0, 1, 2, 5, 14, 20, 60))
        end = a + 4 * size + (rng.choice((0, 0, 0, 2)) if size else 0)
        words = range(a, end, 4)
        funcs.append((a, end, set(rng.sample(words, min(len(words), rng.choice((0, 0, 1, 9)))))))
        if rng.random() < .1:
            funcs.append((a, end + 4 * rng.choice((0, 3)), {a}))        # (two at one place)
        a += 4 * max(1, size + rng.choice((0, 0, 0, 0, -2, 1, 6)))      # (overlapping, or padding between)
    if rng.random() < .1:
        funcs = []
    funcs.sort(key=lambda f: (f[0], f[1], sorted(f[2])))
    data = set(rng.sample(range(base, at + 4, 4), min((at - base) // 4, rng.choice((0, 0, 5, 40)))))
    return sections, funcs, data


def damaged(rng, job):
    """The job cut off, or with a few of its numbers changed."""
    if rng.random() < .4:
        return job[:rng.randrange(len(job))]
    out = bytearray(job)
    for _ in range(rng.choice((1, 3, 20))):
        struct.pack_into('<I', out, 4 * rng.randrange(len(out) // 4), rng.choice((0, 1, 5, 0xFFFFFFFF, 0x80000000, rng.getrandbits(32), rng.getrandbits(8))))
    return bytes(out)


totals = dict.fromkeys(('words', 'functions', 'unaccounted', 'switch_tables', 'tail_calls', 'dynamic_jumps', 'pipe_stores', 'not_code'), 0)
programs_seen = refused = 0
for k in range(o.rounds):
    rng = random.Random(o.seed + k)
    programs = [random_program(rng) for _ in range(rng.choice((1, 3, 12)))]
    jobs, start = [], blood_run.start
    blood_run.start = lambda what, job: jobs.append(job) or start(what, job)
    got = blood_coverage.scan(programs)
    blood_run.start = start
    want = [coverage._scan(*p) for p in programs]
    if got != want or [list(r) for r in got] != [list(r) for r in want] or repr(got) != repr(want):
        i = next((i for i, (a, b) in enumerate(zip(got or [None], want)) if a != b), 0)
        sys.exit(f'seed {o.seed + k}, program {i} differs\n python {want[i]}\n blood  {got and got[i]}')
    programs_seen += len(programs)
    for r in want:
        for name in totals:
            totals[name] += sum(s['words'] for s in r['sections']) if name == 'words' else r[name] if isinstance(r[name], int) else len(r[name])
    with contextlib.redirect_stderr(io.StringIO()) as said:
        result = blood_run.start('coverage', damaged(rng, jobs[0]))
    if result is None:
        refused += 1
        if 'damaged job file' not in said.getvalue():
            sys.exit(f'seed {o.seed + k}: a damaged job was not refused but broke the program: {said.getvalue()}')
    with contextlib.redirect_stderr(io.StringIO()):     # (a cut-off result: none)
        whole = start('coverage', jobs[0])
        if blood_run.read_result(whole[:-4 * rng.randrange(1, len(whole) // 4)], lambda x: blood_coverage._results(x, programs)) is not None:
            sys.exit(f'seed {o.seed + k}: a cut-off result was taken')
if min(totals.values()) == 0:
    sys.exit(f'nothing of a kind was compared: {totals}')

# a register set by another function, seen from one whose own start isn't in the code
pieces = [('a', 0x100, struct.pack('>2I', D(15, 3, 0, 0xCC01), 0x4E800020)), ('b', 0x120, struct.pack('>2I', D(38, 0, 3, 0x8000), 0x4E800020))]
for start_at, stores in ((0x118, 0), (0x100, 1)):
    program = pieces, [(0x100, 0x108, set()), (0x118, 0x128, set())] if start_at != 0x100 else [(0x100, 0x128, set())], set()
    if blood_coverage.scan([program]) != [coverage._scan(*program)] or coverage._scan(*program)['pipe_stores'] != stores:
        sys.exit('a register set by another function')

# jobs the program must refuse
def job(addr=0x100, code=bytes(16), starts=(0x100, 0x108), ends=(0x104, 0x110), counts=(0, 1), tables=(0x108,)):
    j = blood_run.Job()
    j.u32(0x31564C52, 1, 1, addr)
    j.blob(code)
    for numbers in (starts, ends, counts, tables, ()):
        j.list(numbers)
    return j.data()


if blood_run.start('coverage', job()) is None:
    sys.exit('a good job was refused')
for what, bad in {'functions out of order': job(starts=(0x108, 0x100)), 'more tables than counted': job(tables=(0x108, 0x10C)), 'fewer': job(tables=()),
                  'half a word': job(code=bytes(15)), 'an odd section': job(addr=0x101), 'an odd function': job(starts=(0x100, 0x106)),
                  'fewer ends': job(ends=(0x104,)), 'the end of the addresses': job(addr=0xFFFFFFF4)}.items():
    with contextlib.redirect_stderr(io.StringIO()) as said:
        if blood_run.start('coverage', bad) is not None or 'damaged job file' not in said.getvalue():
            sys.exit(f'{what}: not refused')

# what only Python can count
code = bytes(16)
for what, program in {'two sections with one word': ([('a', 0x100, code), ('b', 0x10C, code)], [], set()), 'an odd section': ([('a', 0x102, code)], [], set()),
                      'half a word': ([('a', 0x100, code[:6])], [], set()), 'an odd function': ([('a', 0x100, code)], [(0x102, 0x108, set())], set()),
                      'an address no word has': ([('a', 0x100, code)], [(0x100, 0x108, {-4})], set()), 'data nowhere': ([('a', 0x100, code)], [], {1 << 32}),
                      'the end of the addresses': ([('a', 0xFFFFFFF4, code[:12])], [], set())}.items():
    if blood_coverage.scan([program]) is not None:
        sys.exit(f'{what}: not left to Python')
print(f'{o.rounds} runs, {programs_seen:,} programs the same: ' + ', '.join(f'{n:,} {name.replace("_", " ")}' for name, n in totals.items())
      + f'; {refused} of {o.rounds} damaged jobs refused')
