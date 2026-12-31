#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""test_same_arm.py - does the Blood ARM lifter do exactly what tools/arm/*.py does?

  python tools/blood/test_same_arm.py [--exe recomparch-lift] [--rounds 40] [--seed 1] [--only decode] [--object FILE.elf]
  python tools/blood/test_same_arm.py --help

decode: every Thumb halfword, and random words aimed at every instruction, for every version of the processor and
some odd mixes of features: all fields of the decoded instruction, the registers it reads and writes, NEON's C++.
find: --rounds times 100 random programs (arm_programs.py), and every --object (a linked ELF file): all of Program.
Stops at the first difference and prints it.
"""
import argparse
import os
import random
import re
import struct
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument('--exe', default=os.path.join(HERE, 'recomparch-lift'))
ap.add_argument('--rounds', type=int, default=40)
ap.add_argument('--seed', type=int, default=1)
ap.add_argument('--only', action='append', default=[])
ap.add_argument('--object', action='append', default=[], help='a linked ARM ELF file; with :v7a and the like behind its name for another processor than v6k')
o = ap.parse_args()
os.environ['RECOMP_BLOOD_EXE'] = os.path.abspath(o.exe)
os.environ['RECOMP_BLOOD'] = '0'
import arm_programs  # noqa: E402
import blood_arm    # noqa: E402
import blood_run    # noqa: E402
from arm import flow, isa, neon, thumb2, v5te, v6k   # noqa: E402

FEATURES = {'THUMB': 1, 'V5': 2, 'BLX': 4, 'V6': 8, 'HINTS': 16, 'UNALIGNED': 32, 'V7': 64, 'THUMB2': 128, 'DIV': 256}
ARCHES = {**isa.ARCHES, 'v7a+div': isa.V7A | {'DIV'}}
with open(os.path.join(HERE, 'arm', 'tables.blood'), encoding='utf-8') as fp:
    NAMES = {int(v): n for n, v in re.findall(r'pub const OP_(\w+): u16 = (\d+)', fp.read())}
FLOWS = (None, 'jump', 'call', 'callx', 'return', 'computed', 'computed-call', 'table', 'exception')
EXTS = (None, 'v5te', 'v6k', 'v7a')
SHIFTS = (None, 'lsl', 'lsr', 'asr', 'ror', 'rrx')
features = lambda arch: sum(b for n, b in FEATURES.items() if n in arch)


def blood(what, data):
    os.environ['RECOMP_BLOOD'] = '1'
    try:
        return blood_run.start(what, data)
    finally:
        os.environ['RECOMP_BLOOD'] = '0'


def none(v):
    return 255 if v is None else v


def as_blood(i):
    """An instruction as probe.blood writes it, without its name"""
    if i is None:
        return None
    five, vectors = isinstance(i, v5te.V5Insn), getattr(i, 'vectors', ())
    g = lambda name, other=None: getattr(i, name, other)
    m, shift = g('mem'), g('shift') or (None, None)
    kind = 1 if five else 2 if isinstance(i, v6k.VInsn) else 3 if isinstance(i, neon.NInsn) else 0
    if i.op == 'UNDEF':
        kind = 0
    mem = 0 if m is None else 1 | m.store << 1 | m.signed << 2 | m.add << 3 | m.index << 4 | m.writeback << 5 | m.exclusive << 6 | m.user << 7
    v5 = (i.pre | i.up << 1 | i.writeback << 2 | i.x << 3 | i.y << 4) if five and i.op != 'UNDEF' else 0
    elements = g('elements')
    small = [i.size, i.cond, *(none(g(n)) for n in ('rd', 'rn', 'rm', 'rs', 'ra', 'rt2')), FLOWS.index(i.flow), EXTS.index(i.ext), kind,
             SHIFTS.index(shift[0]), none(shift[1]), elements[0] if elements else none(g('carry')), none(g('lsb')), none(g('width')),
             *(none(g(n)) for n in ('vd', 'vn', 'vm')), v5, m.size if m else 0, m.count if m else 0, len(g('it') or ()), 0]
    flags = (i.imm is not None) | (g('target') is not None) << 1 | bool(g('sets_flags')) << 2 | bool(i.regular) << 3 | bool(g('double')) << 4
    big = [flags, sum(c << 8 * k for k, c in enumerate(g('it') or ())), i.writes, mem, none32(g('reglist')), (g('target') or 0) & 0xFFFFFFFF,
           i.word, max((at for _, at in vectors), default=0), i.reads]
    return small, big, (i.imm or 0) & 0xFFFFFFFFFFFFFFFF


def none32(v):
    return 0xFFFFFFFF if v is None else v


def name_of(i):
    if isinstance(i, neon.NInsn):
        return {'VLD': 'VLDN', 'VST': 'VSTN'}[i.op[:3]] if i.vectors else 'NEON'
    return i.op


def decode_all(words, thumb, arch, label):
    job = blood_run.Job()
    job.u32(0x31445241, features(arch), int(thumb))
    job.list(words)
    got = blood('arm-decode', job.data())
    assert got is not None and got[:4] == b'ARE1'
    texts, at = 4 + 72 * len(words), 4
    for w in words:
        raw = got[at:at + 72]
        at += 72
        op, big, imm = struct.unpack_from('<I', raw, 24)[0], list(struct.unpack_from('<9I', raw, 28)), struct.unpack_from('<Q', raw, 64)[0]
        small = list(raw[:24])
        if thumb:
            python = isa.decode_at(lambda a: w >> 16 if a == 0 else w & 0xFFFF, None, 0, True, arch)
        else:
            python = isa.decode(w, False, arch)
        text = None
        if NAMES[op] == 'NEON':
            n, = struct.unpack_from('<I', got, texts)
            text = got[texts + 4:texts + 4 + n].decode()
            texts += 4 + n
        if python is None:
            if op:
                sys.exit(f'{label} {w:08x}: Python has none, Blood {NAMES[op]}')
            continue
        if python.op == 'UNDEF':
            small[10] = small[19] = 0
        want = as_blood(python)
        if NAMES[op] != name_of(python) or (small, big, imm) != want or text is not None and text != python.code:
            sys.exit(f'{label} {w:08x}: Python {python}\n{want}\n{python.code if text else ""}\nBlood {NAMES[op]}\n{(small, big, imm)}\n{text}')


# words (value, the bits left to chance) around the instructions with few encodings
RARE = [(0xF57FF000, 0xFF), (0xF1000000, 0xF1FFFF), (0x0320F000, 0xF04000FF), (0x012FFF10, 0xF000002F), (0x010F0000, 0xF040FFFF), (0x0120F000, 0xF04F00FF),
        (0x01800F90, 0xF07FF00F), (0x00400090, 0xF00FFF0F), (0x06B00070, 0xF0FFFFFF), (0x06800010, 0xF0FFFFEF), (0x06000F10, 0xF07FF0EF), (0x07000010, 0xF0FFFFEF),
        (0x0E000A00, 0xF0FFF1FF), (0x0EB00A40, 0xF04FF1BF), (0x0C000A00, 0xF1FFF1FF), (0x0E000A10, 0xF0FFFFFF), (0x0E100F10, 0xF00FFFFF), (0xEE100F10, 0x000FFFFF),
        (0x0E000B10, 0xF0FFF0EF), (0xF2000000, 0x01FFFFFF), (0xF2800010, 0x017FFFEF), (0xF3B00000, 0x004FFFFF), (0xF2800040, 0x017FFFBF), (0xF4000000, 0x00EFFFFF),
        (0xF5500000, 0x0AAFFFFF), (0xF4500000, 0x03BFFFFF), (0x016F0F10, 0xF000F00F), (0x01200030, 0xF00FFFCF), (0x01000050, 0xF06FFF0F), (0x01000080, 0xF06FFF6F),
        (0x000000D0, 0xF1EFFF2F), (0x0C400000, 0xF01FFFFF), (0x07A00050, 0xF05FFFAF), (0x07C00010, 0xF01FFF8F), (0x06FF0F30, 0xF000F00F), (0x00600090, 0xF00FFF0F),
        (0x03000000, 0xF04FFFFF), (0x00000090, 0xF1FFFF6F), (0x01000090, 0xF0FFFF0F), (0x0EB20A40, 0xF04DF1BF), (0x0EBA0A40, 0xF045F1BF)]
RARE_WIDE = [(0xF3AF8000, 0xFF), (0xF3BF8F00, 0x7F), (0xF3EF8000, 0xF0F), (0xF3808000, 0x1F0FFF), (0xF7F0A000, 0xF0FFF), (0xFA00F000, 0x1FF0FFF), (0xFB000000, 0x1FFFFFF),
             (0xE8000000, 0x1FFFFFF), (0xEA000000, 0x1FFFFFF), (0xF0000000, 0x7FFFFFF), (0xF0008000, 0x7FFFFFF), (0xF8000000, 0x1FFFFFF), (0xF8000800, 0x1FFFFFF),
             (0xEE000A00, 0xFFF1FF), (0xEC000A00, 0x1FFF1FF), (0xEF000000, 0x10FFFFFF), (0xEF800010, 0x107FFFEF), (0xFFB00000, 0x4FFFFF), (0xF9000000, 0xEFFFFF),
             (0xEE100F10, 0xFFFFF), (0xE8D0F000, 0xF0FFF), (0xFA90F080, 0x6FFF3F), (0xEAC00000, 0xF7FFF), (0xF3000000, 0x4FF7FFF), (0xF8100000, 0x18FFFFF), (0xE8500F00, 0xFF0FF)]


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


def test_decode(rng):
    for name, arch in ARCHES.items():
        if 'THUMB' in arch:
            decode_all([h << 16 | rng.choice((0xF800, 0xE800, 0xF801, 0xE801, rng.getrandbits(16))) for h in range(0x10000)], True, arch, f'{name} Thumb')
    odd = [frozenset(n for n in isa.V7A | {'DIV'} if rng.random() < .7) for _ in range(6)]
    count = 0
    for r in range(o.rounds):
        arches = {**ARCHES, 'odd': rng.choice(odd)}
        for name, arch in arches.items():
            decode_all(some_words(rng, 4000, RARE), False, arch, f'{name} ARM')
            decode_all([w if w >> 27 == 31 or w >> 28 >= 14 else w | 0xE0000000 for w in some_words(rng, 4000, RARE_WIDE)], True, arch, f'{name} Thumb')
            count += 8000
    print(f'decode: all Thumb halfwords and {count} words the same')


def read_elf(path):
    """-> (arch name, (segments, patched), entries)"""
    path, _, arch = path.partition(':')
    with open(path, 'rb') as fp:
        d = fp.read()
    table, = struct.unpack_from('<I', d, 0x20)
    n, = struct.unpack_from('<H', d, 0x30)
    sections = [struct.unpack_from('<10I', d, table + 40 * i) for i in range(n)]
    segments = [(s[3], d[s[4]:s[4] + s[5]], bool(s[2] & 4), not s[2] & 1) for s in sections if s[1] in (1, 0x70000001) and s[2] & 2 and s[5]]
    entry, = struct.unpack_from('<I', d, 24)
    return arch or 'v6k', (sorted(segments), []), [(entry & ~1, bool(entry & 1))]


def find_both(arch, made, entries, options, label):
    """Python's Program and Blood's, the same or the test ends -> Blood's, or None where Python stops with an error, too"""
    image, other = arm_programs.image_of(made), arm_programs.image_of(made)
    try:
        python = flow.python_discover(image, entries, isa.ARCHES[arch], **options)
    except (AttributeError, TypeError, KeyError, IndexError) as e:
        python = e
    os.environ['RECOMP_BLOOD'] = '1'
    options = {'pointers': True, 'gaps': True, 'hints': (), **options}
    done = blood_arm.discover(other, entries, isa.ARCHES[arch], progress=None, python=None, **options)
    os.environ['RECOMP_BLOOD'] = '0'
    if done is None or isinstance(python, Exception):
        if done is None and isinstance(python, Exception):
            return None
        sys.exit(f'{label}: Python {python!r:.300}, Blood {done!r:.300}')
    why = blood_arm.difference(python, done) or image.written != other.written and 'written'
    if why:
        sys.exit(f'{label}: {why:.3000}')
    return done


SEEN = {}


def count(program):
    """What the programs had in them: a test that never meets a thing says nothing about it"""
    for f in program.functions.values():
        for name in ('tables', 'tails', 'falls', 'links', 'unknown', 'bad', 'data', 'made', 'fixed', 'lost', 'pads', 'doors', 'cuts', 'far', 'backs'):
            SEEN[name] = SEEN.get(name, 0) + len(getattr(f, name))
        for why in f.guesses.values():
            SEEN[why] = SEEN.get(why, 0) + 1
    for why in program.found_by.values():
        SEEN[why] = SEEN.get(why, 0) + 1
    for name in ('without_code', 'refused', 'missing', 'written', 'pointed'):
        SEEN[name] = SEEN.get(name, 0) + len(getattr(program, name))


def test_find(rng):
    sys.stderr = open(os.devnull, 'w')      # (blood_arm.py tells of every run)
    refused, compiled = 0, arm_programs.bases()
    for r in range(o.rounds * 100):
        seed = rng.getrandbits(48)
        made = arm_programs.program(random.Random(seed), compiled)
        done = find_both(*made, f'program {seed}')
        if done is None:
            refused += 1
        else:
            count(done)
    for path in o.object:
        arch, made, entries = read_elf(path)
        count(find_both(arch, made, entries, {}, path))
    sys.stderr = sys.__stderr__
    print(f'find: {o.rounds * 100} random programs and {len(o.object)} compiled ones the same, {refused} an error on both sides')
    print('  ' + ', '.join(f'{k}: {v}' for k, v in sorted(SEEN.items())))


TESTS = {'decode': test_decode, 'find': test_find}
if __name__ == '__main__':
    for name, test in TESTS.items():
        if not o.only or name in o.only:
            started = time.time()
            test(random.Random(f'{name} {o.seed}'))
            print(f'  {name}: {time.time() - started:.0f} s')
