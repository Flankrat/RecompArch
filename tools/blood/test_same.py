#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""test_same.py - does the Blood lifter write exactly what RecompArch's Python lifter writes?

  python test_same.py <RecompArch folder> <recomparch-lift program> [--rounds 40] [--seed 1] [--object FILE.o ...]
  python test_same.py --help

Each round makes a program of random functions (every instruction, idioms the analyses look for, jumps, calls,
switch tables) with random game settings, overrides, patch sites, linker-filled words and modules, and compares
labels and text of every function. --object: also the code of PowerPC object files (compiled code, no game's).
Stops at the first difference and prints it. A function the program hands back must be one Python refuses.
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
ap.add_argument('--rounds', type=int, default=40)
ap.add_argument('--seed', type=int, default=1)
ap.add_argument('--object', action='append', default=[])
o = ap.parse_args()
sys.path.insert(0, os.path.join(os.path.abspath(o.repo), 'tools'))
from recipes import all_games   # noqa: E402
os.environ.setdefault('RECOMP_GAME', all_games()[0])
os.environ['RECOMP_BLOOD_EXE'] = os.path.abspath(o.exe)
os.environ['RECOMP_BLOOD'] = '1'
import blood_lift   # noqa: E402
import cafe_recomp  # noqa: E402
import native_layers   # noqa: E402
import ppc          # noqa: E402
import recomp       # noqa: E402
from dol import Section   # noqa: E402

FLAGS = ('fprf', 'div_zero', 'accurate_nans', 'mmu', 'low_dcbz')
PATTERNS = [(p, m) for _, p, m, _, _ in ppc.OPCODES + ppc.ARCH_OPCODES]


class Image:
    """What FuncGen reads of a program (dol.Dol's part)."""

    def __init__(self, sections):
        self.sections = sections

    def read32(self, a):
        for s in self.sections:
            if s.addr <= a < s.end:
                return struct.unpack_from('>I', s.data, a - s.addr)[0]
        return None


class Unit:
    """A release or a module with everything the lifter may ask for."""
    is_func = lambda self, a: a in self.starts or (self.rel is not None and a in self.rel.starts)

    def fname(self, a):
        return self.names[a] if a in self.starts else self.rel.names[a]


def settings_of(unit):
    holder = unit.rel or unit
    return (*(getattr(holder, n) for n in FLAGS), recomp.MMIO_LOWER, recomp.STACK_FORWARD)


def idiom(rng, a, start, end, others):
    """A few words the analyses look for, with small random changes."""
    r = lambda: rng.choice((0, 1, 2, 3, 4, 5, 11, 12, 13, 29, 30, 31))
    d = lambda op, t, b, i: op << 26 | t << 21 | b << 16 | i & 0xFFFF
    mtlr = lambda x: 0x7C0803A6 | x << 21
    mtctr = lambda x: 0x7C0903A6 | x << 21
    mr = lambda t, s: 31 << 26 | s << 21 | t << 16 | s << 11 | 444 << 1
    inside = rng.randrange(start, end, 4)
    x, y = r(), r()
    k = rng.randrange(16)
    if k == 0:    # a hardware access
        off = rng.choice((0x3004, 0x5000, 0x6400, 0x6804, 0x500A, 0x200E, 0x4022, 0x8000, 0x7000))
        return [d(15, x, 0, 0xCC00), d(24, x, x, 0) if rng.random() < .5 else 0x60000000,
                d(rng.choice((32, 36, 40, 42, 44, 33, 34)), y, x, off)]
    if k == 1:    # int to double through the stack
        s = rng.choice((8, 16, 24, 32760))
        w = [d(36, x, 1, s), d(36, y, 1, s + 4), d(50, 1, 1, s)]
        if rng.random() < .3:
            w[0], w[1] = w[1], w[0]
        if rng.random() < .3:
            w.insert(2, d(rng.choice((36, 38, 44, 32, 14)), r(), rng.choice((1, 3)), rng.choice((s, s + 2, s + 8, 40))))
        return w
    if k == 2:    # double to int
        s = rng.choice((8, 16, 24))
        return [d(54, 1, 1, s), d(rng.choice((14, 32, 34)), r(), r(), 4), d(32, x, 1, s + rng.choice((0, 4, 4, 2)))]
    if k == 3:    # a return address made from a constant
        return [d(15, x, 0, inside >> 16), d(rng.choice((24, 14)), x, x, inside), mtlr(x), 0x4E800020]
    if k == 4:
        return [0x7C0004AC, 0x4C00012C] + [0x60000000] * rng.randrange(3) + [mtlr(x), 0x4E800020]
    if k == 5:    # a task switch
        return [d(32, 0, 3, 4), d(32, 1, 3, 0), mtlr(x) if rng.random() < .5 else mtctr(x), rng.choice((0x4E800020, 0x4E800420))]
    if k == 6:
        return [mr(1, x), d(32, y, 1, 8), mtlr(y), 0x4E800020]
    if k == 7:    # a handler table
        return [d(34, 4, 3, 0), 21 << 26 | 4 << 21 | 5 << 16 | 2 << 11 | 22 << 6 | 29 << 1, 31 << 26 | 6 << 21 | 7 << 16 | 5 << 11 | 23 << 1,
                mtlr(6), rng.choice((0x4E800020, 0x4E800021, 0x4D820020, 0x4E800021))]
    if k == 8:    # frames
        return [rng.choice((d(37, 1, 1, -32), d(14, 1, 1, 32), d(14, 1, 1, -32)))]
    if k in (9, 10):   # branches inside
        t = rng.choice((inside, a + 4, a + 8, end))
        link = rng.random() < .3
        if rng.random() < .5:
            return [18 << 26 | (t - a) & 0x03FFFFFC | link]
        return [16 << 26 | rng.choice((12, 4, 20, 16, 18, 0, 8, 2, 10)) << 21 | rng.randrange(32) << 16 | (t - a) & 0xFFFC | link]
    if k in (11, 12) and others:
        return [18 << 26 | (rng.choice(others) - a) & 0x03FFFFFC | (rng.random() < .75)]
    if k == 13:
        return [0x4E800020 if rng.random() < .7 else 19 << 26 | rng.choice((12, 4, 20, 16, 18, 0)) << 21 | rng.randrange(32) << 16
                | rng.choice((16, 528)) << 1 | (rng.random() < .3)]
    if k == 14:
        return [0x4E800420]
    return [mr(x, y), d(14, x, y, rng.randrange(65536)), mtlr(x)]


def quiet_word(rng):
    """A word that ends no walk and touches none of the registers the scenes use."""
    t = rng.randrange(20, 28)
    return rng.choice((14 << 26 | t << 21 | t << 16 | 4, 32 << 26 | t << 21 | 28 << 16 | 8, 31 << 26 | t << 21 | t << 16 | 21 << 11 | 266 << 1,
                       0x60000000, 24 << 26 | t << 21 | t << 16 | 1))


def scene(rng, others):
    """A whole quiet stretch around one pattern, at the exact distances and limits the analyses use."""
    q = lambda n: [quiet_word(rng) for _ in range(n)]
    d = lambda op, t, b, i: op << 26 | t << 21 | b << 16 | i & 0xFFFF
    mtlr = lambda x: 0x7C0803A6 | x << 21
    k = rng.randrange(7)
    if k == 0:    # LR still holds what the caller passed in a register
        return q(rng.randrange(4)) + [mtlr(rng.randrange(2, 13))] + q(rng.randrange(3)) + [0x4E800020]
    if k == 1:    # a handler table: every limit of its index
        mb, sh, me = rng.choice((14, 15, 16, 22, 28)), rng.choice((2, 7, 8, 9, 10)), rng.choice((28, 29, 29, 29, 30))
        index = [d(rng.choice((34, 34, 34, 35, 40, 32)), 4, 3, 0)] if rng.random() < .85 else []
        return (q(rng.randrange(3)) + index + q(rng.randrange(2)) + [21 << 26 | 4 << 21 | 5 << 16 | sh << 11 | mb << 6 | me << 1]
                + q(rng.randrange(2)) + [31 << 26 | 6 << 21 | rng.choice((7, 1, 0, 2)) << 16 | 5 << 11 | 23 << 1, mtlr(6), rng.choice((0x4E800020, 0x4E800021, 0x4D820020))])
    if k == 2:    # a kept stack value, at the end of how far back is looked
        gap = rng.choice((0, 3, 45, 46, 47, 48))
        if rng.random() < .5:
            return [d(54, 1, 1, 16)] + q(gap) + [d(32, 5, 1, rng.choice((16, 20)))]
        return [d(36, 5, 1, 16), d(36, 6, 1, 20)] + q(gap) + [d(50, 1, 1, 16)]
    if k == 3:    # into a context whose stack was just loaded, at the end of the window
        gap = rng.choice((0, 2, 27, 28, 29, 30, 31))
        return ([rng.choice((0x41820008, 0x4E800020, 0x60000000)), 31 << 26 | 3 << 21 | 1 << 16 | 3 << 11 | 444 << 1] + q(gap)
                + [d(32, 5, 1, 4), mtlr(5), 0x4E800020])
    if k == 4:    # code just loaded: how far back "sync; isync" may be
        return [0x7C0004AC, 0x4C00012C] + q(rng.choice((0, 1, 19, 20, 21, 22, 23, 24))) + [mtlr(29), 0x4E800020] + q(rng.randrange(3))
    if k == 5 and others:    # a hardware base held over a call
        x = rng.choice((3, 11, 12, 14, 31))
        return [d(15, x, 0, 0xCC00)] + q(rng.randrange(3)) + ([0x4E800421] if rng.random() < .7 else []) + [d(32, 5, x, 0x3004), d(36, 5, x, 0x6400)]
    x = rng.choice((1, 2, 3, 13, 14))    # a value moved through registers before mtlr
    return q(2) + [d(rng.choice((14, 15, 24)), 5, x, 8), 31 << 26 | 5 << 21 | 6 << 16 | 5 << 11 | 444 << 1, mtlr(6), 0x4E800020]


def random_word(rng):
    if rng.random() < .03:
        return rng.getrandbits(32)
    pattern, mask = rng.choice(PATTERNS)
    w = pattern | rng.getrandbits(32) & ~mask
    if rng.random() < .3 and pattern >> 26 not in (16, 18):   # (the registers with rules of their own)
        w = w & ~(31 << 16) & 0xFFFFFFFF | rng.choice((0, 1, 2, 13)) << 16 & ~mask | pattern
    return w


def random_unit(rng, base, count, rel=None):
    u = Unit()
    u.rel = rel
    ends, a = [], base
    for _ in range(count):
        a += 4 * rng.choice((0, 1, 2, 5, 12, 30, 30, 60, 120))
        ends.append(a)
    starts = [base] + ends[:-1]
    ranges = [(s, e) for s, e in zip(starts, ends) if e > s]
    others = [s for s, _ in ranges] + (sorted(rel.starts) if rel else [])
    words = []
    for s, e in ranges:
        w = []
        if rng.random() < .4:   # (a quiet function: one scene, and nothing else)
            w = [quiet_word(rng) for _ in range(rng.choice((0, 0, 1, 5)))] + scene(rng, others)
            w += [quiet_word(rng) for _ in range((e - s) // 4 - len(w))]
        while len(w) < (e - s) // 4:
            here = s + 4 * len(w)
            w += idiom(rng, here, s, e, others) if rng.random() < .35 else [random_word(rng)]
        words += w[:(e - s) // 4]
    data = struct.pack(f'>{len(words)}I', *words)
    u.dol = Image(([] if rel is None else list(rel.dol.sections)) + [Section('text', 0, 0, base, data)])
    u.funcs = []
    for s, e in ranges:
        f = {'start': s, 'end': e}
        jumps = [a for a in range(s, e, 4) if words[(a - base) // 4] == 0x4E800420]
        if jumps and rng.random() < .8:
            f['jt'] = {str(a): [rng.choice((rng.randrange(s, e, 4), rng.randrange(s, e, 4), others[0])) for _ in range(rng.randrange(1, 9))]
                       for a in jumps if rng.random() < .8}
        u.funcs.append(f)
    u.starts = {s for s, _ in ranges}
    u.names = {s: f'fn_{s:08X}' if rng.random() < .9 else f'fn_x_{s:08X}_y' for s in u.starts}
    every = range(base, ends[-1], 4)
    some = lambda share: {a for a in every if rng.random() < share}
    u.probes = {a: (rng.randrange(8), rng.randrange(32)) for a in some(.002)}
    u.patches = {a: f'patched({a}); // here' for a in some(.002)}
    if rel is None:
        for name in FLAGS:
            setattr(u, name, rng.random() < .3)
        u.overrides = {s: rng.choice(('OSSaveContext', 'OSLoadContext', 'GameSetjmp', 'GameSetjmp2', 'Other')) for s in u.starts if rng.random() < .2}
        u.stack_jumps = {a for a in some(.05) if words[(a - base) // 4] == 0x4E800020}
        u.main_funcs = [(f['start'], f['end']) for f in u.funcs]
        u.unwinders = recomp.find_unwinders(u.dol, u.funcs) - set(u.overrides)
        u.unwinders_ft = recomp.find_unwinders(u.dol, u.funcs, fall_through=True) - set(u.overrides)
    elif rng.random() < .8:
        u.reloc_k, u.canon_lo, u.canon_hi = rng.randrange(40), base, ends[-1]
        u.dyn = {}
        for a in some(.06):
            op = ppc.decode(words[(a - base) // 4]).op
            if rng.random() < .02 or op == 'b' and not words[(a - base) // 4] & 2 or op in recomp.LINKER_FILLED_IMMEDIATE_FORMS:
                u.dyn[a] = 'rel24' if op == 'b' else 'imm'
    u.patch_sites = some(.01)
    if rng.random() < .3:
        u.hot_entries = some(.003)
    return u


def espresso_unit(rng, base, count):
    """A Wii U program: random functions full of what EspressoGen changes, waiting loops and far jumps."""
    u = random_unit(rng, base, count)
    data = bytearray(u.dol.sections[0].data)
    far = [0x01E00000 + 0x10 * k for k in range(20)]
    u.far_jumps = {a: rng.choice(sorted(u.starts)) if rng.random() < .7 else base + 4 * rng.randrange(len(data) // 4) for a in far}
    for f in u.funcs:
        n, at = (f['end'] - f['start']) // 4, 0
        while at < n:
            if rng.random() < .75:
                at += rng.randrange(1, 9)
                continue
            words = special_words(rng, far) if rng.random() < .4 else waiting_loop(rng)
            whole = f['start'] - base + 4 * (at + len(words)) <= len(data)
            if at + len(words) <= n or whole and rng.random() < .3:   # (a loop over two functions, too)
                struct.pack_into(f'>{len(words)}I', data, f['start'] - base + 4 * at, *words)
            at += len(words)
    u.dol = Image([Section('text', 0, 0, base, bytes(data))])
    for name in FLAGS:
        setattr(u, name, False)
    u.overrides, u.probes, u.patches, u.patch_sites, u.stack_jumps, u.hot_entries = {}, {}, {}, set(), set(), set()
    u.main_funcs, u.unwinders, u.unwinders_ft = [], set(), set()
    every = range(base, base + len(data), 4)
    u.dyn = {a: 'imm' for a in every if rng.random() < .05
             and ppc.decode(struct.unpack_from('>I', data, a - base)[0]).op in recomp.LINKER_FILLED_IMMEDIATE_FORMS}
    return u


def special_words(rng, far):
    r = lambda: rng.choice((0, 1, 3, 4, 5, 31))
    x = lambda xo, d, rc=0: [31 << 26 | d << 21 | r() << 16 | r() << 11 | xo << 1 | rc]
    spr = lambda n, xo: [31 << 26 | r() << 21 | (n & 31) << 16 | n >> 5 << 11 | xo << 1]
    k = rng.randrange(8)
    if k == 0:
        return x(20, r()) if rng.random() < .5 else x(150, r(), 1)
    if k == 1:
        return [rng.choice((0x7C0004AC, 0x7C2004AC, 0x7C4004AC, 0x4C00012C, 0x7C0006AC))]
    if k == 2:
        return x(rng.choice((1014, 86, 470, 54, 278)), 0)
    if k in (3, 4):
        return spr(rng.choice((895, 896, 899, 903, 904, 1006, 1007, 1008, 912, 8, 9, 1, 268)), rng.choice((339, 467)))
    if k == 5:    # floats through memory
        return [rng.choice((48, 49, 50, 51, 52, 53, 54, 55, 56, 57, 60, 61)) << 26 | r() << 21 | r() << 16 | rng.randrange(65536)]
    return [18 << 26 | rng.choice(far) | 2 | (rng.random() < .5)]   # (an absolute branch to a short jump)


def waiting_loop(rng):
    """A loop that only waits, or nearly: one word may be wrong for it."""
    r = lambda: rng.choice((0, 3, 4, 5, 6))
    d = lambda op, t, a, i: op << 26 | t << 21 | a << 16 | i & 0xFFFF
    x = lambda xo, t, rc=0: 31 << 26 | t << 21 | r() << 16 | r() << 11 | xo << 1 | rc
    n = rng.choice((1, 2, 3, 4, 9, 10, 11, 12))
    def one(at):
        k = rng.randrange(12)
        if k < 3:
            return d(rng.choice((32, 34, 40, 42)), r(), rng.choice((0, 7, 8, r())), 8)
        if k == 3:
            return x(rng.choice((23, 87, 279, 343, 20)), r())
        if k == 4:
            return rng.choice((0x7C0004AC, 0x4C00012C, 0x7C0006AC, x(54, 0), x(86, 0), x(278, 0), 0x60000000))
        if k == 5:
            return d(rng.choice((14, 15, 24, 25, 26, 27, 28, 29)), r(), rng.choice((0, 7, r())), rng.choice((0, 1)))
        if k == 6:
            return x(rng.choice((266, 40, 266 + 512, 954, 922, 26, 28, 444, 316, 124, 60, 412, 476, 284)), r(), rng.random() < .3)
        if k == 7:
            return 21 << 26 | r() << 21 | r() << 16 | rng.randrange(1 << 15) << 1 | (rng.random() < .3)
        if k in (8, 9):
            return rng.choice((d(11, 0, r(), 1), d(10, 4, r(), 1), x(0, 0), x(32, rng.choice((0, 4, 8)))))
        if k == 10:   # a way out, or not quite
            return 16 << 26 | rng.choice((12, 4, 20, 16)) << 21 | rng.choice((2, 6, 1)) << 16 | 4 * rng.choice((n - at, n - at + 1, n - at - 1, 1)) & 0xFFFC
        return rng.choice((d(36, r(), 7, 0), 0x4E800021, d(48, 1, 7, 0), 0x60000000))
    if rng.random() < .4:   # a clean loop where only the condition fields decide, or whether the jump back links
        field = lambda: rng.choice((0, 0, 1, 6))
        put = lambda: rng.choice((d(11, field() << 2, 5, 0), 31 << 26 | 5 << 21 | 6 << 16 | 5 << 11 | 28 << 1 | 1, 31 << 26 | 5 << 21 | 6 << 16 | 5 << 11 | 28 << 1))
        words = [d(32, 5, 7, 0), put(), 16 << 26 | 12 << 21 | (4 * field() + 2) << 16 | 12 | (rng.random() < .05), put()]
        words = words[:2] + words[3:] if rng.random() < .3 else words
        back, link = -4 * len(words), rng.random() < .15
        return words + [16 << 26 | rng.choice((12, 4, 20)) << 21 | (4 * field() + 2) << 16 | back & 0xFFFC | link if rng.random() < .6
                        else 18 << 26 | back & 0x03FFFFFC | link]
    words = [one(at) for at in range(n)]
    words[0] = d(rng.choice((32, 32, 34, 14)), 5, 7, 0) if rng.random() < .8 else words[0]
    back = -4 * (n - rng.choice((0, 0, 0, 0, 1)))
    if rng.random() < .3:
        return words + [18 << 26 | back & 0x03FFFFFC | (rng.random() < .1)]
    return words + [d(11, 0, 5, 0)] * (rng.random() < .3) + [16 << 26 | rng.choice((12, 4, 4, 20, 16, 0)) << 21 | rng.choice((2, 0, 6)) << 16 | back & 0xFFFC | (rng.random() < .05)]


def object_unit(rng, path):
    """The code of a PowerPC object file, a function at a time by its symbols."""
    d = open(path, 'rb').read()
    shoff, = struct.unpack_from('>I', d, 0x20)
    num, _ = struct.unpack_from('>2H', d, 0x30)
    secs = [struct.unpack_from('>10I', d, shoff + 40 * i) for i in range(num)]
    base, sections, place = 0x80003100, [], {}
    for i, s in enumerate(secs):
        if s[1] == 1 and s[2] & 4 and s[5]:
            place[i] = base
            sections.append(Section('text', 0, 0, base, d[s[4]:s[4] + (s[5] & ~3)]))
            base += (s[5] + 31) & ~31
    funcs = {}
    for s in secs:
        if s[1] == 2:
            for at in range(s[4], s[4] + s[5], 16):
                _, value, size, info, _, sec = struct.unpack_from('>3I2BH', d, at)
                if info & 15 == 2 and sec in place and size >= 4:
                    funcs[place[sec] + value] = place[sec] + value + (size & ~3)
    u = Unit()
    u.rel, u.dol = None, Image(sections)
    u.funcs = [{'start': a, 'end': e} for a, e in sorted(funcs.items())]
    u.starts, u.names = set(funcs), {a: f'fn_{a:08X}' for a in funcs}
    u.probes, u.patches, u.overrides = {}, {}, {}
    for name in FLAGS:
        setattr(u, name, rng.random() < .3)
    u.main_funcs = [(f['start'], f['end']) for f in u.funcs]
    u.unwinders = recomp.find_unwinders(u.dol, u.funcs)
    u.unwinders_ft = recomp.find_unwinders(u.dol, u.funcs, fall_through=True)
    return u


def compare_scan(rng, u, what):
    """The hardware-access scan against tools/native_layers.py _walk, over code full of such accesses."""
    words = []
    for _ in range(3000):
        t, b, x = rng.choice((0, 3, 4, 5, 12, 13, 14, 31)), rng.choice((0, 2, 3, 4, 5, 12, 13, 14, 31)), rng.choice((0, 4, 8, 0x3000, 0x6C00, 0xFFF0))
        op = rng.choice((15, 14, 14, 24, 32, 32, 34, 36, 36, 37, 40, 44, 45, 52, 54, 46, 47, 31, 21, 16, 10, 63, 56))
        w = op << 26 | t << 21 | b << 16 | x
        if op == 15:
            w = 15 << 26 | t << 21 | rng.choice((0, 0, 0, b)) << 16 | rng.choice((0xCC00, 0xCD00, 0xC800, 0xCC01, 0xCE00, 0x8040, 0x8041))
        words.append(rng.choice((0x48000101, 0x4E800421, 0x4E800021, 0x4E800020)) if rng.random() < .03 else w)
    image = Image([Section('text', 0, 0, 0x81000000, struct.pack('>3000I', *words) + b'ab')] + list(u.dol.sections))
    image.text = image.sections
    funcs = [{'start': 0x81000000 + 4 * k, 'end': 0x81000000 + 4 * min(k + n, 3010)} for k, n in ((k, rng.randrange(80)) for k in range(0, 3000, 40))]
    got = blood_lift.hardware_accesses(image, funcs)
    table, ptrs, want = native_layers._read_words(image), {}, []
    for f in funcs:
        native_layers._walk(table, f, {}, lambda b, st, a: None, lambda k, v: ptrs.__setitem__(k, v))
    for f in funcs:
        native_layers._walk(table, f, ptrs, lambda b, st, a, s=f['start']: want.append((s, a, st)), lambda k, v: None)
    got = [g for g in got if native_layers.block_of(g[1])]
    if got != want:
        at = next((i for i, (a, b) in enumerate(zip(got, want)) if a != b), min(len(got), len(want)))
        sys.exit(f'{what}: hardware scan differs at {at}: Blood {got[at:at + 1]}, Python {want[at:at + 1]}')
    return len(want)


def compare(units, what):
    """Both lifters over the units: (functions, words, refused by both, seconds of Python, of Blood)."""
    asked = [(u, 0, u.funcs, len(getattr(u, 'main_funcs', ())), u.names) for u in units]
    t = time.perf_counter()
    got = blood_lift.lift(asked, recomp.Body, recomp.display_name, settings_of)
    blood = time.perf_counter() - t
    if got is None:
        sys.exit(f'{what}: the program failed')
    words = refused = count = 0
    t = time.perf_counter()
    for number, u in enumerate(units):
        for f in u.funcs:
            count += 1
            words += (f['end'] - f['start']) // 4
            try:
                want = (recomp.FuncGen if getattr(u, 'far_jumps', None) is None else cafe_recomp.EspressoGen)(u, f).gen()
            except (ValueError, struct.error) as e:
                want = e
            body = got.get((number, f['start']))
            if isinstance(want, Exception):
                if body is not None:
                    sys.exit(f'{what}: {f["start"]:08X}: Python refuses ({want}), Blood translates')
                refused += 1
            elif body is None:
                sys.exit(f'{what}: {f["start"]:08X}: handed back, but Python translates it')
            else:
                try:
                    blood_lift.same(want, body, f)
                except SystemExit as e:
                    sys.exit(f'{what} ({", ".join(n for n in FLAGS if getattr(u.rel or u, n))}): {e}')
    return count, words, refused, time.perf_counter() - t, blood


total, scanned = [0, 0, 0], 0
for k in range(o.rounds):
    rng = random.Random(o.seed + k)
    main = random_unit(rng, 0x80003100, 60)
    units = [main] + [random_unit(rng, 0x80500000 + 0x100000 * m, 25, main) for m in range(rng.randrange(3))]
    for i, v in enumerate(compare(units, f'seed {o.seed + k}')[:3]):
        total[i] += v
    for i, v in enumerate(compare([espresso_unit(rng, 0x02000000, 60)], f'seed {o.seed + k}, Wii U')[:3]):
        total[i] += v
    scanned += compare_scan(rng, main, f'seed {o.seed + k}')
if o.rounds:
    print(f'hardware scan: {scanned:,} accesses the same')
    print(f'random: {total[0]:,} functions, {total[1]:,} instructions the same; {total[2]} refused by both')
for path in o.object:
    c, w, r, py, bl = compare([object_unit(random.Random(1), path)], path)
    print(f'{os.path.basename(path)}: {c:,} functions, {w:,} instructions the same; Python {py:.2f} s, Blood {bl:.2f} s with its files')
