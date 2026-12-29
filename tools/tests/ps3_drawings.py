# SPDX-License-Identifier: GPL-3.0-or-later
"""PlayStation 3: a table of small drawings, each for one thing the graphics processor can do, and what has to come out.

Every operation of its corner ("vertex") and pixel programs, with parts changed about, minus, "absolute", masks, scales and
numbers that are none; tests, stencil, mixing, textures and corners of every kind. What has to come out is worked out here, in
double precision, from what the operations are said to mean (OpenGL and its NV_ extensions), not from how runtime/ps3/rsx does it.

make() gives the file that tools/ps3_test/programs/list.c reads and draws, and check() compares what it wrote back. A number
comes back as its 32 bits: a program's last instructions take it apart into the four bytes of a pixel, so nothing is lost.
By hand: ps3_drawings.py ps3_run list.elf [options]"""
import math
import pathlib
import random
import struct
import subprocess
import sys
import tempfile

NAN, INF = math.nan, math.inf
WIDE, HIGH = 256, 256
COLOUR = (0, 0x100000, 0x200000, 0x300000)
DEPTH, TEXTURE, PROGRAMS, CORNERS = 0x400000, 0x500000, 0x700000, 0x800000
LOCAL_SIZE = 0xF900000  # all of the graphics memory; its last bytes hold a program, too
IN, TEMP, K = 2, 1, 3  # what a corner program's operand is
REG, PIN, PK = 0, 1, 2  # and a pixel program's
LESS, EQUAL, GREATER, NOT_EQUAL, AT_LEAST, ALWAYS = 1, 2, 4, 5, 6, 7


def bits(f):
    return struct.unpack(">I", struct.pack(">f", f))[0]


def single(f):
    """The nearest number of 32 bits."""
    if f != f or math.isinf(f):
        return f
    try:
        return struct.unpack(">f", struct.pack(">f", f))[0]
    except OverflowError:
        return math.copysign(INF, f)


def over(a, b):
    if a != a or b != b or (b == 0 and a == 0):
        return NAN
    return math.copysign(INF, a) * math.copysign(1, b) if b == 0 else a / b


def times(a, b):
    try:
        return a * b
    except OverflowError:
        return INF


def exp2(x):
    return NAN if x != x else INF if x >= 128 else 0.0 if x < -150 else 2.0 ** x


def log2(x):
    return NAN if x != x or x < 0 else -INF if x == 0 else INF if x == INF else math.log2(x)


def root(x):  # 1 / the square root
    return NAN if x != x or x < 0 else math.copysign(INF, x) if x == 0 else 0.0 if x == INF else 1 / math.sqrt(x)


def floor(x):
    return x if x != x or math.isinf(x) else float(math.floor(x))


def light(x, y, w):
    most = 128 - 1 / 256
    y, w = max(y, 0.0), min(max(w, -most), most)
    return 1.0, max(x, 0.0), (1.0 if w == 0 else exp2(w * log2(y))) if x > 0 else 0.0, 1.0


def held(x):
    return 0.0 if x != x else min(max(x, 0.0), 1.0)


def order(kind, a, b, none):
    """The set-if operations by OpenGL's order: never, less, equal, ... ; "none": the answer where one side is not a number."""
    if a != a or b != b:
        return none
    return float(kind >> (0 if a < b else 1 if a == b else 2) & 1)


def smallest(a, b):
    return NAN if a != a or b != b else min(a, b)


def largest(a, b):
    return NAN if a != a or b != b else max(a, b)


def dot(a, b, n):
    return [sum(times(a[k], b[k]) for k in range(n))] * 4


def each(f):
    return lambda a, b, c: [f(a[k], b[k], c[k]) for k in range(4)]


def ordered(kind, corner):
    return each(lambda a, b, c: order(kind, a, b, NAN if corner else float(kind == NOT_EQUAL)))


BOTH = {  # the same in both kinds of programs
    "MOV": each(lambda a, b, c: a), "MUL": each(lambda a, b, c: times(a, b)), "MAD": each(lambda a, b, c: times(a, b) + c),
    "DP3": lambda a, b, c: dot(a, b, 3), "DP4": lambda a, b, c: dot(a, b, 4), "DST": lambda a, b, c: [1.0, times(a[1], b[1]), a[2], b[3]],
    "MIN": each(lambda a, b, c: smallest(a, b)), "MAX": each(lambda a, b, c: largest(a, b)),
    "FRC": each(lambda a, b, c: a - floor(a)), "FLR": each(lambda a, b, c: floor(a)), "STR": lambda a, b, c: [1.0] * 4, "SFL": lambda a, b, c: [0.0] * 4,
}
CORNER_FOUR = {  # corner programs, four numbers at once: operation, what it does with a, b and c
    1: BOTH["MOV"], 2: BOTH["MUL"], 3: each(lambda a, b, c: a + c), 4: BOTH["MAD"], 5: BOTH["DP3"],
    6: lambda a, b, c: [dot(a, b, 3)[0] + b[3]] * 4, 7: BOTH["DP4"], 8: BOTH["DST"], 9: BOTH["MIN"], 10: BOTH["MAX"],
    11: ordered(LESS, True), 12: ordered(AT_LEAST, True), 14: BOTH["FRC"], 15: BOTH["FLR"], 16: ordered(EQUAL, True), 17: BOTH["SFL"],
    18: ordered(GREATER, True), 19: ordered(3, True), 20: ordered(NOT_EQUAL, True), 21: BOTH["STR"],
    22: each(lambda a, b, c: a if a != a else float((a > 0) - (a < 0))),
}


def near_one(x):  # 1 / x, never quite nothing and never quite everything
    i = over(1.0, x)
    return math.copysign(min(max(abs(i), 2.0 ** -64), 2.0 ** 64), i)


def split(x):
    x = abs(x)
    if x == 0:
        return -INF, 1.0, -INF, 1.0
    e = math.floor(math.log2(x))
    return float(e), x / 2.0 ** e, math.log2(x), 1.0


CORNER_ONE = {  # for one number (some look at more), which goes everywhere
    1: lambda c: c, 2: lambda c: [over(1.0, c[0])] * 4, 3: lambda c: [near_one(c[0])] * 4, 4: lambda c: [root(c[0])] * 4,
    5: lambda c: [exp2(floor(c[0])), c[0] - floor(c[0]), exp2(c[0]), 1.0], 6: lambda c: split(c[0]), 7: lambda c: light(c[0], c[1], c[3]),
    13: lambda c: [log2(c[0])] * 4, 14: lambda c: [exp2(c[0])] * 4, 15: lambda c: [math.sin(c[0])] * 4, 16: lambda c: [math.cos(c[0])] * 4,
}


def halves(x, y):
    return struct.unpack(">f", struct.pack(">ee", y, x))[0]


def normal(a, b, c):
    f = root(dot(a, a, 3)[0])
    return [times(a[0], f), times(a[1], f), times(a[2], f), a[3]]


PIXEL = {
    1: BOTH["MOV"], 2: BOTH["MUL"], 3: each(lambda a, b, c: a + b), 4: BOTH["MAD"], 5: BOTH["DP3"], 6: BOTH["DP4"], 7: BOTH["DST"],
    8: BOTH["MIN"], 9: BOTH["MAX"], 10: ordered(LESS, False), 11: ordered(AT_LEAST, False), 12: ordered(3, False), 13: ordered(GREATER, False),
    14: ordered(NOT_EQUAL, False), 15: ordered(EQUAL, False), 16: BOTH["FRC"], 17: BOTH["FLR"], 0x1A: lambda a, b, c: [over(1.0, a[0])] * 4,
    0x1B: lambda a, b, c: [root(a[0])] * 4, 0x1C: lambda a, b, c: [exp2(a[0])] * 4, 0x1D: lambda a, b, c: [log2(a[0])] * 4,
    0x1E: lambda a, b, c: light(a[0], a[1], a[3]), 0x1F: each(lambda a, b, c: a * b + (1 - a) * c), 0x20: BOTH["STR"], 0x21: BOTH["SFL"],
    0x22: lambda a, b, c: [math.cos(a[0])] * 4, 0x23: lambda a, b, c: [math.sin(a[0])] * 4, 0x26: lambda a, b, c: [exp2(b[0] * log2(a[0]))] * 4,
    0x2E: lambda a, b, c: [dot(a, b, 2)[0] + c[0]] * 4, 0x38: lambda a, b, c: dot(a, b, 2), 0x39: normal,
    0x3A: lambda a, b, c: [over(v, b[0]) for v in a], 0x3B: lambda a, b, c: [v * root(b[0]) if v or b[0] else NAN for v in a],
}


# ---------------------------------------------------------------- instructions
def swizzle(parts, first_low):
    n = ["xyzw".index(p) for p in (parts * 4)[:4]]
    return sum(v << (2 * k if first_low else 6 - 2 * k) for k, v in enumerate(n))


def source(kind, index=0, parts="xyzw", minus=False):
    """An operand of a corner program."""
    return kind | (index << 2 if kind == TEMP else 0) | swizzle(parts, False) << 8 | minus << 16


NOTHING = source(IN)


def corner(four=0, one=0, a=NOTHING, b=NOTHING, c=NOTHING, reads=0, constant=0, to=63, to_one=63, out=31, out_four=False, mask=15, mask_one=15, absolute=(0, 0, 0),
           saturate=False, sets=False, second=False, test=None, on="xyzw", indexed=None, last=False):
    """One instruction of a corner program. Masks: 1 x, 2 y, 4 z, 8 w. indexed: (address register, part). test: only where it passes."""
    turned = lambda m: sum((m >> k & 1) << (3 - k) for k in range(4))
    jump = one in (9, 11, 12)
    w0 = (out_four << 30 | sets << 29 | saturate << 26 | second << 25 | absolute[2] << 23 | absolute[1] << 22 | absolute[0] << 21 | to << 15
          | (test is not None and not jump) << 13 | (ALWAYS if test is None else test) << 10 | swizzle(on, False) << 2)
    if indexed:
        w0 |= indexed[0] << 24 | "xyzw".index(indexed[1])
    return [w0, one << 27 | four << 22 | constant << 12 | reads << 8 | a >> 9, (a << 23 | b << 6 | c >> 11) & 0xFFFFFFFF,
            (c << 21 | turned(mask_one) << 17 | turned(mask) << 13 | to_one << 7 | out << 2 | (indexed is not None) << 1 | last) & 0xFFFFFFFF]


def pixel_source(kind, index=0, parts="xyzw", minus=False, half=False):
    return kind | index << 2 | half << 8 | swizzle(parts, True) << 9 | minus << 17


def pixel(op, to=0, a=0, b=0, c=0, reads=1, unit=0, constant=None, mask=15, half=False, sets=False, precision=0, saturate=False, nowhere=False, test=ALWAYS, on="xyzw",
          absolute=(0, 0, 0), scale=0, twice=False, last=False):
    words = [last | to << 1 | half << 7 | sets << 8 | mask << 9 | reads << 13 | unit << 17 | twice << 21 | precision << 22 | op << 24 | nowhere << 30 | saturate << 31,
             a | test << 18 | swizzle(on, True) << 21 | absolute[0] << 29, b | absolute[1] << 18 | scale << 28, c | absolute[2] << 18]
    return words + ([bits(v) for v in constant] if constant else [])


SHOW = [pixel(0x28, to, a=pixel_source(REG, 8, part), last=to == 4) for to, part in ((0, "x"), (2, "y"), (3, "z"), (4, "w"))]  # register 8 into four pictures


class Table:
    """The commands, and beside them what is wanted: (name, target, x, y, the pixel) or a number in four targets."""

    def __init__(self, loose=0):
        self.words, self.commands, self.memory = [], [], {}
        self.numbers, self.pixels, self.depths = [], [], []
        self.loose, self.cell, self.program_at, self.slot = loose, 0, PROGRAMS, 0
        self.random = random.Random(138)

    # ---- the file
    def one(self, method, *values):
        self.words += [2, len(values) + 1, len(values) << 18 | method, *values]

    def floats(self, method, *values):
        self.one(method, *map(bits, values))

    def store(self, place, words):
        self.words += [1, place, len(words), *words]

    def store_bytes(self, place, data):
        self.store(place, struct.unpack(f">{len(data) // 4}I", data))

    # ---- the parts of a drawing
    def next(self, count=1):
        """Free places of 2 x 2 pixels: their left upper pixels."""
        places = [((self.cell + k) % (WIDE // 2) * 2, (self.cell + k) // (WIDE // 2) * 2) for k in range(count)]
        self.cell += count
        assert self.cell <= WIDE * HIGH // 4, "no more room in the picture"
        return places

    def corner_program(self, instructions):
        self.one(0x1E9C, 0), self.one(0x1EA0, 0)
        for i in instructions:
            self.one(0xB80, *i)

    def pixel_program(self, instructions, place=None):
        words = [(w << 16 | w >> 16) & 0xFFFFFFFF for i in instructions for w in i]
        if place is None:
            place, self.program_at = self.program_at, (self.program_at + 4 * len(words) + 63) & ~63
            assert self.program_at < CORNERS
        self.store(place, words)
        self.one(0x8E4, place | 1)

    def targets(self, four, pitch=WIDE * 4):
        self.one(0x220, 0x1F if four else 1)
        self.one(0x1D60, 0x40)

    def box(self, x, y, size=2, z=0.0, inputs=(), wide=None, turn=False):
        """Two triangles; inputs: (number, what all four corners have, or a list of four). z from -1 to 1. turn: seen from behind."""
        wide = wide or size
        self.one(0x1808, 8)
        places = [(x, y), (x + wide, y), (x + wide, y + size), (x, y + size)]
        for k in ((0, 1, 2, 3) if turn else (0, 3, 2, 1)):  # (its front goes round against the clock)
            for number, v in inputs:
                self.floats(0x1C00 + 16 * number, *(v[k] if isinstance(v[0], tuple) else v))
            px, py = places[k]
            self.floats(0x1C00, px / (WIDE / 2) - 1, 1 - py / (HIGH / 2), z[k] if isinstance(z, list) else z, 1)
        self.one(0x1808, 0)

    def number(self, name, at, want, allow):
        """A number in register 8 of a pixel program that ends with SHOW."""
        self.numbers.append((name, at, [single(w) for w in want], allow))

    def colour(self, name, at, want, allow=0, target=0):  # red, green, blue, alpha from 0 to 255
        self.pixels.append((name, target, *at, want, allow))


PASS = [corner(1, a=source(IN), reads=0, out=0, out_four=True), corner(1, a=source(IN), reads=3, out=1, out_four=True)]
PASS += [corner(1, a=source(IN), reads=8 + n, out=7 + n, out_four=True, last=n == 2) for n in range(3)]


def mixture(t, plain=False):
    """How an operand is changed: parts, minus, absolute; and the function that does it here."""
    if plain:
        return "xyzw", False, False, list
    parts, minus, absolute = "".join(t.random.choice("xyzw") for _ in range(4)), t.random.random() < .5, t.random.random() < .4

    def change(v):
        v = [v["xyzw".index(p)] for p in parts]
        v = [abs(f) for f in v] if absolute else v
        return [-f for f in v] if minus else v
    return parts, minus, absolute, change


def some(t):  # an ordinary number; often one of a few, so that two are the same now and then
    return t.random.choice((0.0, 1.0, -1.0, 0.5, 2.0, -3.0)) if t.random.random() < .5 else single(t.random.uniform(-6, 6))


ODD = ((NAN, INF, -INF, 1.0), (1.0, NAN, 2.0, NAN), (0.5, -1.0, INF, 1.0))  # a, b, c


def apply(old, new, mask):
    return [n if mask >> k & 1 else o for k, (o, n) in enumerate(zip(old, new))]


SEED = (5.0, 6.0, 7.0, 8.0)  # what stands where nothing is written


# ---------------------------------------------------------------- the operations
def corner_operations(t):
    t.targets(True)
    t.one(0x1EFC, 100, *map(bits, SEED), *map(bits, (12345.0, 1e30, -1e30, 0)))
    t.pixel_program([pixel(1, 8, a=pixel_source(PIN), reads=4), *SHOW])
    head = [corner(1, a=source(IN), reads=0, out=0, out_four=True), corner(1, a=source(IN), reads=9, to=11), corner(1, a=source(IN), reads=10, to=12), corner(1, a=source(K), constant=100, to=3)]
    # The result is in register 3. "Not a number" and "too large" don't travel well from corner to pixel: 12345 and +-1e30 stand for them
    tail = [corner(1, a=source(TEMP, 3), sets=True), corner(1, a=source(K, 0, "x"), constant=101, to=4),
            corner(9, a=source(TEMP, 3), b=source(K, 0, "y"), constant=101, to=5), corner(10, a=source(TEMP, 5), b=source(K, 0, "z"), constant=101, to=5),
            corner(1, a=source(TEMP, 5), to=4, test=AT_LEAST), corner(1, a=source(TEMP, 5), to=4, test=LESS),
            corner(1, a=source(TEMP, 4), out=7, out_four=True, last=True)]

    def travels(v):
        return 12345.0 if v != v else min(max(v, -1e30), 1e30)
    for four, operations in ((True, CORNER_FOUR), (False, CORNER_ONE)):
        for op, does in operations.items():
            for variant in range(4):
                (pa, na, aa, fa), (pb, nb, ab, fb), (pc, nc, ac, fc) = (mixture(t, variant == 0) for _ in range(3))
                mask, saturate, odd = 15 if variant in (0, 3) else t.random.randrange(1, 15), variant == 2, variant == 3
                if four:
                    i = corner(op, a=source(IN, 0, pa, na), b=source(TEMP, 11, pb, nb), c=source(TEMP, 12, pc, nc), reads=8, to=3, mask=mask, saturate=saturate, absolute=(aa, ab, ac))
                else:
                    if odd:
                        continue
                    i = corner(0, op, c=source(IN, 0, pc, nc), reads=8, to_one=3, mask_one=mask, saturate=saturate, absolute=(0, 0, ac))
                if odd:  # numbers that are none come from the program, as constants
                    t.one(0x1EFC, 104, *(bits(f) for v in ODD for f in v))
                    i = corner(op, a=source(TEMP, 13), b=source(TEMP, 11), c=source(TEMP, 12), to=3)
                    t.corner_program([head[0], *(corner(1, a=source(K), constant=104 + n, to=(13, 11, 12)[n]) for n in range(3)), head[3], i, *tail])
                else:
                    t.corner_program(head + [i] + tail)
                for at in t.next(1 if odd else 6):
                    v = ODD if odd else [[some(t) for _ in range(4)] for _ in range(3)]
                    if not four:
                        v[0] = v[0] if op not in (15, 16) else [f / 2 for f in v[0]]
                        r = does(fc(v[0]))
                    else:
                        r = does(*(v if odd else (fa(v[0]), fb(v[1]), fc(v[2]))))
                    r = apply(SEED, [held(f) if saturate else f for f in r], mask)
                    t.box(*at, inputs=() if odd else ((8, v[0]), (9, v[1]), (10, v[2])))
                    t.number(f"corner program, {'four' if four else 'one'} {op}, variant {variant}, {v}", at, [travels(f) for f in r], 4)


def pixel_operations(t):
    t.targets(True)
    t.corner_program(PASS)
    for op, does in PIXEL.items():
        for variant in range(5):
            (pa, na, aa, fa), (pb, nb, ab, fb), (pc, nc, ac, fc) = (mixture(t, variant == 0) for _ in range(3))
            mask, saturate, scale, odd = 15 if variant in (0, 4) else t.random.randrange(1, 15), variant == 2, t.random.choice((1, 2, 3, 5, 6, 7)) if variant in (1, 3) else 0, variant == 4
            if op == 0x26:  # powers: of what is above 0
                na, aa, fa = False, True, lambda v, p=pa: [abs(v["xyzw".index(q)]) or 1.0 for q in p]
            if odd and op in (0x22, 0x23, 0x26, 0x1E, 0x39, 0x3B, 0x1F):
                continue  # (what these give for such numbers is said nowhere)
            code = [pixel(1, 8, a=pixel_source(PK), constant=SEED)]
            if odd:
                code += [pixel(1, 10 + n, a=pixel_source(PK), constant=ODD[n]) for n in range(3)] + [pixel(op, 8, a=pixel_source(REG, 10), b=pixel_source(REG, 11), c=pixel_source(REG, 12))]
            else:
                code += [pixel(1, 11, a=pixel_source(PIN), reads=5), pixel(1, 12, a=pixel_source(PIN), reads=6),
                         pixel(op, 8, a=pixel_source(PIN, 0, pa, na), b=pixel_source(REG, 11, pb, nb), c=pixel_source(REG, 12, pc, nc), reads=4, mask=mask, saturate=saturate, scale=scale, absolute=(aa, ab, ac))]
            t.pixel_program(code + SHOW)
            for at in t.next(1 if odd else 6):
                v = ODD if odd else [[some(t) for _ in range(4)] for _ in range(3)]
                if op == 0x26:
                    v[0] = [abs(f) or 1.0 for f in v[0]]
                a, b, c = v if odd else (fa(v[0]), fb(v[1]), fc(v[2]))
                r = [times(f, (1, 2, 4, 8, 1, .5, .25, .125)[scale]) for f in does(a, b, c)]
                r = apply(SEED, [held(f) if saturate else f for f in r], mask)
                if op in (8, 9):  # (which of the two it is then is said nowhere)
                    r = [None if a[k] != a[k] or b[k] != b[k] else f for k, f in enumerate(r)] if odd else r
                if op == 0x39 and not any(a[:3]):
                    continue
                t.box(*at, inputs=() if odd else ((8, v[0]), (9, v[1]), (10, v[2])))
                t.number(f"pixel program, {op:#x}, variant {variant}, {v}", at, [0.0 if f is None else f for f in r], [NAN if f is None else 8 for f in r])


def pixel_packing(t):
    """Two halves or four bytes in one number, there and back; half and "fixed" precision; half registers."""
    t.targets(True)
    v = (0.3, 1.2, -2.5, 100.0)
    half = [struct.unpack(">e", struct.pack(">e", f))[0] for f in v]
    fixed = [math.floor(min(max(f, -2), 2047 / 1024) * 1024 + 0.5) / 1024 for f in v]
    byte = [math.floor(held(f) * 255 + 0.5) for f in v]
    a, r = pixel_source(PK), lambda n, parts="xyzw", h=False: pixel_source(REG, n, parts, half=h)
    cases = {
        "two halves": ([pixel(0x24, 8, a=a, constant=v)], [halves(*half[:2])] * 4),
        "two halves and back": ([pixel(0x24, 7, a=a, constant=v), pixel(0x25, 8, a=r(7))], half[:2] * 2),
        "four bytes": ([pixel(0x27, 8, a=a, constant=v)], [struct.unpack("<f", bytes(byte))[0]] * 4),
        "four bytes and back": ([pixel(0x27, 7, a=a, constant=v), pixel(0x28, 8, a=r(7))], [f / 255 for f in byte]),
        "half precision": ([pixel(1, 8, a=a, constant=v, precision=1)], half),
        "fixed precision": ([pixel(1, 8, a=a, constant=v, precision=2)], fixed),
        "a half register": ([pixel(1, 13, a=a, constant=v, half=True), pixel(1, 8, a=r(13, "wzyx", True))], half[::-1]),
        "half registers inside a whole one": ([pixel(1, 12, a=a, constant=v, half=True), pixel(1, 13, a=a, constant=(1.0, 2.0, 3.0, 4.0), half=True), pixel(1, 8, a=r(6))],
                                             [halves(*half[:2]), halves(*half[2:]), halves(1.0, 2.0), halves(3.0, 4.0)]),
        "where the pixel is": ([pixel(1, 8, a=pixel_source(PIN), reads=0)], None),
        "which side is seen": ([pixel(1, 8, a=pixel_source(PIN), reads=14)], [1.0] * 4),
    }
    for name, (code, want) in cases.items():
        t.pixel_program(code + SHOW)
        at, = t.next()
        t.box(*at)
        t.number(name, at, want or [at[0] + 0.5, at[1] + 0.5, 0.5, 1.0], 4)
    t.pixel_program([pixel(1, 8, a=pixel_source(PIN, 0, "zzzz"), reads=0), *SHOW])  # how far away it is, pushed, but not past the ends
    t.one(0xA68, 1)
    for push, want in ((0.0, 0.5), (1e9, 1.0), (-1e9, 0.0)):
        at, = t.next()
        t.floats(0xA78, 0.0, push)
        t.box(*at)
        t.number(f"a pixel's depth pushed by {push}", at, [want] * 4, 4)
    t.one(0xA68, 0), t.floats(0xA78, 0.0, 0.0)


def conditions(t):
    """Every test, in both kinds of programs and with both condition registers of the corners'; jumps on switches; addresses."""
    t.targets(True)
    signs, other = (-1.0, 0.0, 2.0, NAN), (0.0, 3.0, -4.0, 1.0)
    passes = lambda test, v: test == ALWAYS or (test == NOT_EQUAL if v != v else bool(order(test, v, 0.0, 0)))
    t.corner_program(PASS)
    for test in range(8):
        for on in ("xyzw", "wzyx"):
            t.pixel_program([pixel(1, 8, a=pixel_source(PK), constant=SEED), pixel(1, a=pixel_source(PK), constant=signs, sets=True, nowhere=True),
                             pixel(1, 8, a=pixel_source(PK), constant=(1.0, 2.0, 3.0, 4.0), test=test, on=on), *SHOW])
            at, = t.next()
            t.box(*at)
            t.number(f"pixel program: test {test} on {on}", at, [k + 1.0 if passes(test, signs["xyzw".index(p)]) else SEED[k] for k, p in enumerate(on)], 0)
    t.pixel_program([pixel(1, 8, a=pixel_source(PIN), reads=4), *SHOW])
    t.one(0x1EFC, 100, *(bits(f) for v in (SEED, signs, other, (1.0, 2.0, 3.0, 4.0), (9.0,) * 4) for f in v))
    show = lambda parts="xyzw": corner(1, a=source(TEMP, 3, parts), out=7, out_four=True, last=True)
    place, seed = PASS[0], corner(1, a=source(K), constant=100, to=3)
    for second in (False, True):
        for test in range(8):
            t.corner_program([place, seed, corner(1, a=source(K), constant=101, sets=True), corner(1, a=source(K), constant=102, sets=True, second=True),
                              corner(1, a=source(K), constant=103, to=3, test=test, on="yxwz", second=second), show()])
            at, = t.next()
            t.box(*at)
            v = [(other if second else signs)[k] for k in (1, 0, 3, 2)]
            t.number(f"corner program: test {test}, register {int(second)}", at, [k + 1.0 if passes(test, v[k]) else SEED[k] for k in range(4)], 0)
    for one, name in ((9, "go to"), (11, "call")):  # they ask whether any part passes
        for test, jumps in ((LESS, True), (EQUAL, True), (0, False), (ALWAYS, True)):
            target = source(IN) & ~0xFF00 | 5 << 8  # instruction 5
            t.corner_program([place, seed, corner(1, a=source(K), constant=101, sets=True), corner(0, one, c=target, test=test), corner(1, a=source(K), constant=104, to=3), show()])
            at, = t.next()
            t.box(*at)
            t.number(f"corner program: {name}, test {test}", at, SEED if jumps else [9.0] * 4, 0)
    t.one(0x1FF8, 1 << 21 | 1 << 2)
    for switch in (21, 2, 20, 0):
        for wanted in (0, 1):  # a jump if the switch is on, or off
            is_on, target = switch in (21, 2), 4 << 8 | wanted << 7 | switch << 2 | 2
            t.corner_program([place, seed, corner(0, 17, c=target), corner(1, a=source(K), constant=104, to=3), show()])
            at, = t.next()
            t.box(*at)
            t.number(f"corner program: switch {switch}, jump at {wanted}", at, SEED if is_on == wanted else [9.0] * 4, 0)
    t.one(0x1FF8, 0)
    t.one(0x1EFC, 90, *(bits(f) for v in ((1.4, 2.6, -1.5, 3.0), (0.0,) * 4) for f in v))
    t.one(0x1EFC, 200, *(bits(float(k)) for k in range(32)))
    for op, whole in ((13, (1, 2, -2, 3)), (23, (1, 3, -1, 3))):  # down, or to the nearest
        for register in (0, 1):
            for k, part in enumerate("xyzw"):
                t.corner_program([place, corner(op, a=source(K), constant=90, to=register), corner(1, a=source(K), constant=202, to=3, indexed=(register, part)), show()])
                at, = t.next()
                t.box(*at)
                t.number(f"corner program: address {op}, register {register}, {part}", at, [4.0 * (2 + whole[k]) + n for n in range(4)], 0)


# ---------------------------------------------------------------- what happens to a pixel afterwards
def plain(t):  # the corner's colour, as it is, into one target
    t.targets(False)
    t.corner_program(PASS)
    t.pixel_program([pixel(1, 0, a=pixel_source(PIN), reads=1, last=True)])


RESULTS = {0x1E00: lambda s, r: s, 0: lambda s, r: 0, 0x1E01: lambda s, r: r, 0x1E02: lambda s, r: min(s + 1, 255), 0x1E03: lambda s, r: max(s - 1, 0),
           0x8507: lambda s, r: (s + 1) & 255, 0x8508: lambda s, r: (s - 1) & 255, 0x150A: lambda s, r: ~s & 255}


def stencil_and_depth(t):
    plain(t)
    red, green = (1.0, 0.0, 0.0, 1.0), (0.0, 1.0, 0.0, 1.0)
    depths = (0.0, 0.5, -0.5)  # nearer is smaller; the second drawing's is 0
    t.one(0xA6C, 0x207, 1, 1)
    for kind in range(8):
        for first in depths:
            at, = t.next()
            t.one(0xA6C, 0x207), t.box(*at, z=first, inputs=((3, red),))
            t.one(0xA6C, 0x200 | kind), t.box(*at, inputs=((3, green),))
            seen = order(kind, 0.0, first, 0)
            t.colour(f"depth: order {kind}, {first} is there", at, (0, 255, 0, 255) if seen else (255, 0, 0, 255))
    t.one(0xA6C, 0x207)
    # stencil: a value, then a test and what follows. Front and back have rules of their own if both are on
    for what, then in RESULTS.items():
        for old in (0, 7, 255):
            for case in range(3):  # the test fails; something nearer is there; it passes
                for behind in (False, True):
                    at, = t.next()
                    t.one(0x348, 1, 255, 0x207, old, 255, 0x1E01, 0x1E01, 0x1E01), t.one(0x328, 0), t.one(0xA6C, 0x207)
                    t.box(*at, inputs=((3, red),))
                    mine = [1, 255, 0x207 if case else 0x200, 0x5A, 255, *(what if k == case else 0x1E00 for k in range(3))]
                    others = [1, 255, 0x207, 0x77, 255, 0x1E01, 0x1E01, 0x1E01]
                    t.one(0x348, *(others if behind else mine)), t.one(0x328, *(mine if behind else others))
                    t.one(0xA6C, 0x204 if case == 1 else 0x207)
                    t.box(*at, z=0.0, inputs=((3, green),), turn=behind)
                    t.colour(f"stencil: {what:#x} at {old}, case {case}, behind {behind}", at, (0, 255, 0, 255) if case == 2 else (255, 0, 0, 255))
                    t.depths.append((f"stencil left by {what:#x} at {old}, case {case}, behind {behind}", *at, then(old, 0x5A)))
    t.one(0xA6C, 0x207), t.one(0x328, 0)
    for kind in range(8):  # its test: the reference stands on the left, both sides looked at through a mask
        for reference in (0x12, 0x13, 0x11):
            at, = t.next()
            t.one(0x348, 1, 255, 0x207, 0xA2, 255, 0x1E01, 0x1E01, 0x1E01), t.box(*at, inputs=((3, red),))
            t.one(0x348, 1, 0x0F, 0x200 | kind, reference | 0x40, 0x0F, 0, 0, 0x1E01), t.box(*at, inputs=((3, green),))
            passes = order(kind, reference & 15, 2, 0)
            t.colour(f"stencil: order {kind}, {reference:#x}", at, (0, 255, 0, 255) if passes else (255, 0, 0, 255))
            t.depths.append((f"stencil through a mask: order {kind}, {reference:#x}", *at, 0xA0 | (reference & 15 if passes else 0)))
    t.one(0x348, 0)
    # pushed back past the end, or nearer than the beginning: still drawn, and held at the end. Cut is what lies outside before that
    t.one(0xA68, 1)
    for z, push, want in ((1.0, 4.0, 1.0), (-1.0, -4.0, 0.0), (0.0, 0.0, 0.5), (1.5, -1e7, None), (0.0, 1e9, 1.0)):
        at, = t.next()
        t.one(0xA68, 0), t.box(*at, inputs=((3, red),)), t.one(0xA68, 1)
        t.floats(0xA78, 0.0, push)
        t.box(*at, z=z, inputs=((3, green),))
        t.colour(f"pushed: {z} by {push}", at, (255, 0, 0, 255) if want is None else (0, 255, 0, 255))
        t.depths.append((f"depth pushed: {z} by {push}", *at, None, 0.5 if want is None else want))
    # what is pushed is held between 0 and 1, wherever the range for cutting lies; only with bit 4 at that range's ends
    t.floats(0x394, 0.25, 0.75)
    for control, push, want in ((1, 1e9, 1.0), (1, -1e9, 0.0), (0x10, 1e9, 0.75), (0x10, -1e9, 0.25)):
        at, = t.next()
        t.one(0x1D78, control), t.floats(0xA78, 0.0, push)
        t.box(*at, inputs=((3, green),))
        t.colour(f"pushed by {push}, range 0.25 to 0.75, control {control:#x}", at, (0, 255, 0, 255))
        t.depths.append((f"depth pushed by {push}, range 0.25 to 0.75, control {control:#x}", *at, None, want))
    # A range that goes beyond what can be stored holds nothing back. One that has no beginning lets nothing through, and a push that is no
    # number ends at 0: what the console makes of these two isn't known; they are here so that card and processor do the same
    t.floats(0xA78, 0.0, 0.0)
    for control, near, far, push, want in ((0x10, -1.0, 2.0, 0.0, 0.5), (0x10, -3.0, 1.0, 0.0, 0.5), (0x10, 0.0, 4.0, 0.0, 0.5), (1, NAN, 1.0, 0.0, None), (1, 0.0, NAN, 0.0, None), (1, 0.0, INF, 0.0, 0.5), (1, -INF, 1.0, 0.0, 0.5), (1, 0.0, 1.0, NAN, 0.0)):
        at, = t.next()
        t.one(0xA68, 0), t.one(0x1D78, 1), t.floats(0x394, 0.0, 1.0), t.box(*at, z=1.0, inputs=((3, red),))
        t.one(0xA68, 1), t.one(0x1D78, control), t.floats(0x394, near, far), t.floats(0xA78, 0.0, push)
        t.box(*at, inputs=((3, green),))
        name = f"range {near} to {far}, pushed by {push}, control {control:#x}"
        t.colour(name, at, (255, 0, 0, 255) if want is None else (0, 255, 0, 255))
        t.depths.append((f"depth, {name}", *at, None, 1.0 if want is None else want))
    t.one(0xA68, 0), t.floats(0xA78, 0.0, 0.0)
    # Cut at a range that goes beyond 0 to 1: what lies between is drawn, and stored as 0 or 1. Held to a range of next to nothing: all is there
    for control, near, far, z, want in ((1, -1.0, 2.0, 1.4, 1.0), (1, -1.0, 2.0, -1.4, 0.0), (1, -1.0, 2.0, 4.0, None), (1, -1.0, 2.0, -5.0, None), (1, 0.0, 2.0, 1.4, 1.0), (1, 0.0, 2.0, -1.4, None),
                                        (1, -1.0, 1.0, -1.4, 0.0), (1, -1.0, 1.0, 1.4, None), (1, 0.5, 2.0, -0.5, None), (1, 0.5, 2.0, 1.4, 1.0), (1, -3e38, 3e38, 1.4, 1.0), (1, -3e38, 3e38, -0.5, 0.25),
                                        (0x10, 0.0, 2e-39, 1.0, 0.0), (0x10, 0.0, 2e-39, -1.0, 0.0), (0x10, 0.5, 0.5, 1.0, 0.5)):
        at, = t.next()
        t.one(0x1D78, 1), t.floats(0x394, 0.0, 1.0), t.box(*at, z=0.5, inputs=((3, red),))
        t.one(0x1D78, control), t.floats(0x394, near, far), t.box(*at, z=z, inputs=((3, green),))
        name = f"range {near} to {far}, control {control:#x}, at {z}"
        t.colour(name, at, (255, 0, 0, 255) if want is None else (0, 255, 0, 255))
        t.depths.append((f"depth, {name}", *at, None, 0.75 if want is None else want))
    t.floats(0x394, 0.0, 1.0), t.one(0x1D78, 1)
    # a place on the screen that is no number: nothing is drawn
    for method, usual in ((0xA20, WIDE / 2), (0xA24, HIGH / 2), (0xA28, .5), (0xA30, WIDE / 2), (0xA34, -HIGH / 2), (0xA38, .5)):
        at, = t.next()
        t.box(*at, z=0.5, inputs=((3, red),))
        t.floats(method, NAN), t.box(*at, inputs=((3, green),)), t.floats(method, usual)
        t.colour(f"no number in {method:#x}", at, (255, 0, 0, 255))
    t.one(0x1D78, 0x10)  # held instead of cut
    for z, want in ((1.5, 1.0), (-1.5, 0.0)):
        at, = t.next()
        t.box(*at, z=z, inputs=((3, green),))
        t.colour(f"held: {z}", at, (0, 255, 0, 255))
        t.depths.append((f"depth held: {z}", *at, None, want))
    t.one(0x1D78, 1), t.one(0xA70, 0, 0)
    # how solid a pixel must be: just below the limit, at it, and above
    for kind in range(8):
        for alpha in (99, 100, 101):
            at, = t.next()
            t.one(0x304, 0), t.box(*at, inputs=((3, red),))
            t.one(0x304, 1, 0x200 | kind, 100), t.box(*at, inputs=((3, (0.0, 1.0, 0.0, alpha / 255)),))
            t.colour(f"solid enough: order {kind}, {alpha}", at, (0, 255, 0, alpha) if order(kind, alpha, 100, 0) else (255, 0, 0, 255))
    t.one(0x304, 0)


def mixing(t):
    plain(t)
    new, old, fixed = (0.8, 0.4, 0.2, 0.6), (0.2, 0.6, 1.0, 0.4), (0.2, 0.8, 0.6, 0.4)
    t.one(0x31C, *(sum(round(fixed[k] * 255) << s for k, s in ((3, 24), (0, 16), (1, 8), (2, 0))),))
    factors = {0: lambda k: 0, 1: lambda k: 1, 0x300: lambda k: new[k], 0x301: lambda k: 1 - new[k], 0x302: lambda k: new[3], 0x303: lambda k: 1 - new[3], 0x304: lambda k: old[3],
               0x305: lambda k: 1 - old[3], 0x306: lambda k: old[k], 0x307: lambda k: 1 - old[k], 0x308: lambda k: 1 if k == 3 else min(new[3], 1 - old[3]),
               0x8001: lambda k: fixed[k], 0x8002: lambda k: 1 - fixed[k], 0x8003: lambda k: fixed[3], 0x8004: lambda k: 1 - fixed[3]}
    rules = {0x8006: lambda a, b, n, o: a + b, 0x800A: lambda a, b, n, o: a - b, 0x800B: lambda a, b, n, o: b - a, 0x8007: lambda a, b, n, o: min(n, o), 0x8008: lambda a, b, n, o: max(n, o)}
    cases = [(f, g, 0x8006, 0x8006) for f in factors for g in (0, 1)] + [(g, f, 0x8006, 0x8006) for f in factors for g in (0, 1)]
    cases += [(0x302, 0x303, r, 0x8006) for r in rules] + [(1, 1, 0x8006, r) for r in rules]
    for (f, g, rule, for_alpha) in cases:
        at, = t.next()
        t.one(0x310, 0), t.box(*at, inputs=((3, old),))
        t.one(0x310, 1), t.one(0x314, f << 16 | f, g << 16 | g), t.one(0x320, for_alpha << 16 | rule)
        t.box(*at, inputs=((3, new),))
        want = [255 * held(rules[for_alpha if k == 3 else rule](new[k] * factors[f](k), old[k] * factors[g](k), new[k], old[k])) for k in range(4)]
        t.colour(f"mixing: {f:#x}, {g:#x}, rule {rule:#x}, alpha's {for_alpha:#x}", at, want, 1)
    # alpha with factors of its own
    at, = t.next()
    t.one(0x310, 0), t.box(*at, inputs=((3, old),))
    t.one(0x310, 1), t.one(0x314, 0 << 16 | 1, 1 << 16 | 0), t.one(0x320, 0x80068006), t.box(*at, inputs=((3, new),))
    t.colour("mixing: alpha on its own", at, [255 * v for v in (*new[:3], old[3])], 1)
    t.one(0x310, 0)
    # a target without alpha counts as solid, for each factor that asks (and its fourth byte is nobody's)
    for f in (0x304, 0x305, 0x308):
        at, = t.next()
        t.box(*at, inputs=((3, old),))
        t.one(0x208, 1 << 8 | 2 << 5 | 5), t.one(0x310, 1), t.one(0x314, f << 16 | f, 0)
        t.box(*at, inputs=((3, new),))
        t.one(0x310, 0), t.one(0x208, 1 << 8 | 2 << 5 | 8)
        t.colour(f"mixing into a target without alpha: {f:#x}", at, [255 * new[k] if f == 0x304 else 0 for k in range(3)] + [None], 1)


# ---------------------------------------------------------------- textures
def texel_formats():
    """Name, number, bytes of a picture of 4 x 4 (line by line), and its pixels as red, green, blue, alpha from 0 to 1."""
    r = random.Random(5)
    raw = bytes(r.randrange(256) for _ in range(64))
    two = [raw[2 * k] << 8 | raw[2 * k + 1] for k in range(16)]
    f = lambda v, low, n: (v >> low & (1 << n) - 1) / ((1 << n) - 1)
    yield "one byte", 1, 1, raw[:16], [(raw[k] / 255,) * 4 for k in range(16)]
    yield "1, 5, 5, 5", 2, 2, raw[:32], [(f(v, 10, 5), f(v, 5, 5), f(v, 0, 5), f(v, 15, 1)) for v in two]
    yield "4, 4, 4, 4", 3, 2, raw[:32], [(f(v, 8, 4), f(v, 4, 4), f(v, 0, 4), f(v, 12, 4)) for v in two]
    yield "5, 6, 5", 4, 2, raw[:32], [(f(v, 11, 5), f(v, 5, 6), f(v, 0, 5), 1) for v in two]
    yield "8, 8, 8, 8", 5, 4, raw, [tuple(raw[4 * k + n] / 255 for n in (1, 2, 3, 0)) for k in range(16)]
    yield "two bytes", 11, 2, raw[:32], [(raw[2 * k] / 255,) * 2 + (raw[2 * k + 1] / 255,) * 2 for k in range(16)]
    yield "8, 8, 8 and nothing", 30, 4, raw, [tuple(raw[4 * k + n] / 255 for n in (1, 2, 3)) + (1,) for k in range(16)]
    # blocks: two colours of 5, 6, 5 bits with the low byte first, then 2 bits a pixel; before them, in the larger ones, alpha
    pick = 0xE41B27D8
    for name, number, kinds in (("blocks of 8 bytes", 6, ("four", "three")), ("blocks with 4 bits of alpha", 7, ("plain",)), ("blocks with mixed alpha", 8, ("eight", "six"))):
        for kind in kinds:
            c = (0x4321, 0xB9D6) if kind in ("three",) else (0xB9D6, 0x4321)
            one, other = ([f(v, 11, 5), f(v, 5, 6), f(v, 0, 5)] for v in c)
            mix = lambda a: [x * (1 - a) + y * a for x, y in zip(one, other)]
            choice = [one, other, mix(1 / 3), mix(2 / 3)] if kind != "three" else [one, other, mix(1 / 2), [0, 0, 0]]
            alpha = [1.0] * 16 if kind != "three" else [0.0 if pick >> 2 * k & 3 == 3 else 1.0 for k in range(16)]
            head = b""
            if kind == "plain":
                head, alpha = raw[:8], [(raw[k // 2] >> 4 * (k & 1) & 15) / 15 for k in range(16)]
            elif number == 8:
                a, b = (200, 40) if kind == "eight" else (40, 200)
                ramp = [a, b] + [((7 - n) * a + n * b) / 7 for n in range(1, 7)] if a > b else [a, b] + [((5 - n) * a + n * b) / 5 for n in range(1, 5)] + [0, 255]
                numbers = [(3 * k + 2) % 8 for k in range(16)]
                head = bytes((a, b)) + sum(n << 3 * k for k, n in enumerate(numbers)).to_bytes(6, "little")
                alpha = [ramp[n] / 255 for n in numbers]
            yield f"{name}, {kind}", number, 8 if number == 6 else 16, head + struct.pack("<HHI", *c, pick), [(*choice[pick >> 2 * k & 3], alpha[k]) for k in range(16)]


def open_texture(t, offset, number, size, pitch, how=1, wrap=(3, 3), levels=1, remap=0xAAE4, least=0.0, most=12.0, border=0, swizzled=False, bias=0.0):
    wide, high = size
    t.one(0x1A00, offset, levels << 16 | 0x8000 | (number | (0 if swizzled else 0x20)) << 8 | 2 << 4 | 8 | 1, 3 << 16 | wrap[1] << 8 | wrap[0],
          1 << 31 | int(least * 256) << 19 | int(most * 256) << 7, remap, how << 24 | how << 16 | int(bias * 256) & 0x1FFF, wide << 16 | high, border)
    t.one(0x1840, 1 << 20 | pitch)


def textures(t):
    t.targets(False)
    t.corner_program(PASS)
    look = lambda op=0x17, **more: [pixel(op, 0, a=pixel_source(PIN), reads=4, last=True, **more)]
    whole = lambda c: [255 * v for v in c]
    middle = lambda x, y, w=4, h=4, *more: ((x + .5) / w, (y + .5) / h, *(more or (0.0, 1.0)))
    t.pixel_program(look())
    at_memory = TEXTURE
    swizzled = lambda x, y: x & 1 | (y & 1) << 1 | (x & 2) << 1 | (y & 2) << 2
    for name, number, size, data, want in texel_formats():
        blocks = 6 <= number <= 8
        orders = (False,) if blocks else (False, True)
        for turned in orders:
            picture = bytearray(len(data))
            for k in range(16):
                if not blocks:
                    to = swizzled(k % 4, k // 4) if turned else k
                    picture[to * size:(to + 1) * size] = data[k * size:(k + 1) * size]
            t.store_bytes(at_memory, bytes(data if blocks else picture))
            open_texture(t, at_memory, number, (4, 4), size if blocks else 4 * size, swizzled=turned)
            at_memory += 256
            for k in range(16):
                at, = t.next()
                t.box(*at, inputs=((8, middle(k % 4, k // 4)),))
                t.colour(f"texture: {name}{', swizzled' if turned else ''}, pixel {k}", at, whole(want[k]), 1)
    # where the coordinates leave the picture, one beside the other, nearest pixel and smooth
    data = bytes(v for k in range(4) for v in (255, 40 + 50 * k, 250 - 60 * k, 20 * k))
    row = [tuple(data[4 * k + n] for n in (1, 2, 3, 0)) for k in range(4)]
    edge = (200, 100, 50, 25)
    t.store_bytes(at_memory, data * 4)
    texel = {1: lambda n: row[n % 4], 2: lambda n: row[n % 8 if n % 8 < 4 else 7 - n % 8], 3: lambda n: row[min(max(n, 0), 3)], 4: lambda n: row[n] if 0 <= n < 4 else edge,
             5: lambda n: row[n] if 0 <= n < 4 else edge, 6: lambda n: row[min(n if n >= 0 else -1 - n, 3)], 7: lambda n: (row + [edge] * 99)[n if n >= 0 else -1 - n], 8: lambda n: (row + [edge] * 99)[n if n >= 0 else -1 - n]}
    for wrap, pick in texel.items():
        for smooth in (False, True):
            open_texture(t, at_memory, 5, (4, 4), 16, how=2 if smooth else 1, wrap=(wrap, 3), border=25 << 24 | 200 << 16 | 100 << 8 | 50)
            for x in (-5.3, -4.0 + .125, -2.2, -0.3, 0.2, 1.7, 3.8, 4.4, 6.1, 9.9):
                at, = t.next()
                t.box(*at, inputs=((8, (x / 4, .5, 0.0, 1.0)),))
                place = min(max(x, 0), 4) if wrap == 5 else min(max(x, -4), 4) if wrap == 8 else x  # these two hold the place, not the pixel
                if smooth:
                    n, part = math.floor(place - .5), place - .5 - math.floor(place - .5)
                    want = [a * (1 - part) + b * part for a, b in zip(pick(n), pick(n + 1))]
                else:
                    n = math.floor(place)
                    want = pick(min(n, 3) if wrap == 5 else min(n, 3) if wrap == 8 else n)
                t.colour(f"texture: wrap {wrap}{', smooth' if smooth else ''}, at {x}", at, want, 2)
    at_memory += 256
    # smaller versions: 8 x 8 red, 4 x 4 green, 2 x 2 blue, 1 x 1 white, all of one colour
    colours = [(255, 0, 0, 255), (0, 255, 0, 255), (0, 0, 255, 255), (255, 255, 255, 255)]
    argb = [struct.pack(">I", a << 24 | r << 16 | g << 8 | b) for r, g, b, a in colours]
    t.store_bytes(at_memory, argb[0] * 64 + argb[1] * 32 + argb[2] * 16 + argb[3] * 8)
    between = lambda d: [a * (1 - d % 1) + b * (d % 1) for a, b in zip(colours[int(d)], colours[min(int(d) + 1, 3)])]
    nearest = lambda d: colours[min(math.floor(d + .5), 3)]
    levels = {1: lambda d: colours[0], 2: lambda d: colours[0], 3: nearest, 4: nearest, 5: between, 6: between}
    for how, pick in levels.items():
        open_texture(t, at_memory, 5, (8, 8), 32, how=how, levels=4)
        t.one(0x1A14, 1 << 24 | how << 16)
        t.pixel_program(look(0x2F))  # the size is said: the fourth number
        for d in (0.0, 0.25, 0.75, 1.0, 1.5 + .125, 2.25, 3.0):
            at, = t.next()
            t.box(*at, inputs=((8, (.5, .5, 0.0, d)),))
            t.colour(f"texture: filter {how}, size {d}", at, pick(d), 2)
        t.pixel_program([pixel(0x17, 0, a=pixel_source(PIN), reads=4, last=True)])
        for d, bias in ((0, 0), (1, 0), (2, 0), (0, 1.5), (2, -1.25)):  # the size follows from the neighbours, moved by the texture's own number
            at, = t.next()
            open_texture(t, at_memory, 5, (8, 8), 32, how=how, levels=4, bias=bias)
            t.one(0x1A14, 1 << 24 | how << 16 | int(bias * 256) & 0x1FFF)
            far = 2 * 2 ** d / 8
            t.box(*at, inputs=((8, [(0.0, 0.0, 0.0, 1.0), (far, 0.0, 0.0, 1.0), (far, far, 0.0, 1.0), (0.0, far, 0.0, 1.0)]),))
            t.colour(f"texture: filter {how}, {2 ** d} pixels a step, moved by {bias}", at, pick(max(d + bias, 0)), 2)
    open_texture(t, at_memory, 5, (8, 8), 32, how=5, levels=4)
    t.one(0x1A14, 1 << 24 | 5 << 16)
    for name, code, want in (("moved by the program", look(0x31), between(1.5)),
                             ("slopes from the program", [pixel(1, 1, a=pixel_source(PK), constant=(0.0, 0.5, 0, 0)), pixel(1, 2, a=pixel_source(PK), constant=(0.25, 0.0, 0, 0)),
                                                          pixel(0x19, 0, a=pixel_source(PIN), b=pixel_source(REG, 1), c=pixel_source(REG, 2), reads=4, last=True)], colours[2]),
                             ("divided by its last part", look(0x18), None)):
        at, = t.next()
        t.pixel_program(code)
        if want is None:
            t.box(*at, inputs=((8, [(1.0, 1.0, 0.0, 2.0), (1.0 + 4 / 8 * 2, 1.0, 0.0, 2.0), (1.0 + 4 / 8 * 2, 2.0, 0.0, 2.0), (1.0, 2.0, 0.0, 2.0)]),))
            want = colours[1]  # (two pixels a step once divided, four before)
        else:
            t.box(*at, inputs=((8, [(0.0, 0.0, 0.0, 1.5), (2 / 8, 0.0, 0.0, 1.5), (2 / 8, 2 / 8, 0.0, 1.5), (0.0, 2 / 8, 0.0, 1.5)]),))
        t.colour(f"texture: {name}", at, want, 2)
    for least, most, d, want in ((1.5, 12.0, 0.0, 1.5), (0.0, 1.25, 3.0, 1.25)):
        at, = t.next()
        open_texture(t, at_memory, 5, (8, 8), 32, how=5, levels=4, least=least, most=most)
        t.pixel_program(look(0x2F))
        t.box(*at, inputs=((8, (.5, .5, 0.0, d)),))
        t.colour(f"texture: size {d} held between {least} and {most}", at, between(want), 2)
    at_memory += 1024
    # each part of the answer: nothing, everything, or any part of the picture; and "twice, less one"
    t.store_bytes(at_memory, bytes((40, 80, 120, 200)) * 16)
    t.pixel_program(look())
    parts = (40, 80, 120, 200)  # alpha, red, green, blue
    for remap in (0xAAE4, 0xAA1B, 0xAA00, 0x55E4, 0x00E4, 0x99E4, 0xA639):
        at, = t.next()
        open_texture(t, at_memory, 5, (4, 4), 16, remap=remap)
        t.box(*at, inputs=((8, middle(1, 1)),))
        v = [(0, 255, parts[remap >> 2 * k & 3], parts[remap >> 2 * k & 3])[remap >> (8 + 2 * k) & 3] for k in range(4)]  # alpha, red, green, blue
        t.colour(f"texture: parts {remap:#x}", at, (v[1], v[2], v[3], v[0]))
    open_texture(t, at_memory, 5, (4, 4), 16)
    t.pixel_program(look(twice=True))
    at, = t.next()
    t.box(*at, inputs=((8, middle(1, 1)),))
    t.colour("texture: twice, less one", at, [max(2 * v - 255, 0) for v in (80, 120, 200, 40)], 1)


# ---------------------------------------------------------------- corners
def corners(t):
    """Every kind of number a corner can be made of, from memory and one by one; every way triangles follow from corners."""
    t.targets(True)
    t.corner_program(PASS)
    t.pixel_program([pixel(1, 8, a=pixel_source(PIN), reads=4), *SHOW])
    start = CORNERS
    values = (0.5, -0.25, 1.0, -1.0)
    kinds = {
        0: (">4B", (10, 20, 30, 40), lambda v: [f / 255 for f in v], (2, 1, 0, 3)), 1: (">4h", (100, -200, 32767, -32768), lambda v: [max(f / 32767, -1.0) for f in v], None),
        2: (">4f", values, list, None), 3: (">4e", values, list, None), 4: (">4B", (10, 20, 30, 40), lambda v: [f / 255 for f in v], None),
        5: (">4h", (100, -200, 32767, -32768), lambda v: [float(f) for f in v], None), 7: (">4B", (10, 20, 30, 40), lambda v: [float(f) for f in v], None),
    }
    for kind, (form, v, does, turned) in kinds.items():
        for size in (1, 2, 3, 4):
            at, = t.next()
            x, y = at
            stride, data = 32, b""
            for px, py in ((x, y), (x + 2, y), (x + 2, y + 2), (x, y + 2)):
                data += (struct.pack(">4f", px / (WIDE / 2) - 1, 1 - py / (HIGH / 2), 0, 1) + struct.pack(form, *v)).ljust(stride, b"\0")
            t.store_bytes(start, data)
            t.one(0x1FF0, 1 | 1 << 8)
            t.one(0x1740, stride << 8 | 4 << 4 | 2), t.one(0x1680, start)
            t.one(0x1740 + 32, stride << 8 | size << 4 | kind), t.one(0x1680 + 32, start + 16)
            t.one(0x1808, 8), t.one(0x1814, 3 << 24), t.one(0x1808, 0)
            start += 256
            got = [0.0, 0.0, 0.0, 1.0]
            for k in range(size):
                got[turned[k] if turned else k] = does(v)[k]
            t.number(f"corners from memory: kind {kind}, {size} of them", at, got, 2)
    t.one(0x1FF0, 0)
    whole, half = (300, -400, 32767, -32768), lambda a, b: (a & 0xFFFF) | (b & 0xFFFF) << 16
    ways = {
        "four floats": (0x1C00, 16, [bits(v) for v in values], values), "three floats": (0x1500, 16, [bits(v) for v in values[:3]], (*values[:3], 1.0)),
        "two floats": (0x1880, 8, [bits(v) for v in values[:2]], (*values[:2], 0.0, 1.0)), "four bytes": (0x1940, 4, [40 << 24 | 30 << 16 | 20 << 8 | 10], [v / 255 for v in (10, 20, 30, 40)]),
        "two whole numbers": (0x1900, 4, [half(*whole[:2])], (300.0, -400.0, 0.0, 1.0)), "four whole numbers": (0x1980, 8, [half(*whole[:2]), half(*whole[2:])], [float(v) for v in whole]),
        "four numbers from -1 to 1": (0xA80, 8, [half(*whole[:2]), half(*whole[2:])], [max(v / 32767, -1.0) for v in whole]),
    }
    for name, (method, each_, words, want) in ways.items():
        at, = t.next()
        t.floats(0x1C00 + 16 * 8, 0, 0, 0, 0)
        t.one(method + each_ * 8, *words)
        t.box(*at)
        t.number(f"a corner's {name}", at, want, 2)
    # whole numbers make corners, too, when they go to input 0: a box over all of the picture's half, cut out by the scissor
    for method, words in ((0x1900, lambda x, y: [half(x, y)]), (0x1980, lambda x, y: [half(x, y), half(0, 1)])):
        at, = t.next()
        t.one(0x8C0, 2 << 16 | at[0], 2 << 16 | at[1])
        t.floats(0x1C00 + 16 * 8, *values)
        t.one(0x1808, 8)
        for x, y in ((-1, 1), (1, 1), (1, -1), (-1, -1)):
            t.one(method, *words(x, y))
        t.one(0x1808, 0)
        t.one(0x8C0, WIDE << 16, HIGH << 16)
        t.number(f"corners given by {method:#x}", at, values, 2)
    # one colour for all of a triangle: which corner's it is shows which triangles were made of which corners
    plain(t)
    t.one(0x368, 0x1D00)
    colour = lambda n: (n * 20 / 255, 1.0, 0.0, 1.0)
    square = lambda x, y: ((x, y), (x + 4, y), (x + 4, y + 4), (x, y + 4))
    shapes = {
        5: ((0, 0), (4, 0), (0, 4), (4, 0), (4, 4), (0, 4)), 6: ((0, 0), (0, 4), (4, 0), (4, 4), (8, 0), (8, 4)), 7: ((0, 0), (4, 0), (4, 4), (0, 4)), 8: square(0, 0) + square(4, 0),
        9: ((0, 0), (0, 4), (4, 0), (4, 4), (8, 0), (8, 4)), 10: ((0, 0), (4, 0), (4, 4), (0, 4)),
    }
    # pixel (0, 0) of each square of 4 x 4 lies in its upper left triangle, (3, 3) in its lower right one; (3, 0) and (0, 3) in the others
    seen = {5: {(0, 0): 2, (3, 3): 5}, 6: {(0, 0): 2, (3, 3): 3, (4, 0): 4, (7, 3): 5}, 7: {(3, 0): 2, (0, 3): 3}, 8: {(0, 0): 3, (3, 3): 3, (4, 0): 7, (7, 3): 7}, 9: {(0, 0): 3, (3, 3): 3, (4, 0): 5, (7, 3): 5},
            10: {(3, 0): 0, (0, 3): 0}}
    for cull in (0, 0x404, 0x405):  # everything goes round the same way: all of it is seen, or nothing (strips turn every second one)
        t.one(0x1830, cull or 0x405, 0x901), t.one(0x183C, 1 if cull else 0)
        for kind, places in shapes.items():
            t.cell = (t.cell + 127) // 128 * 128 if t.cell % 128 > 120 else t.cell
            (x, y), t.cell = t.next()[0], t.cell + 3
            t.one(0x1808, kind)
            for n, (px, py) in enumerate(places):
                t.floats(0x1C00 + 16 * 3, *colour(n))
                t.floats(0x1C00, (x + px) / (WIDE / 2) - 1, 1 - (y + py) / (HIGH / 2), 0, 1)
            t.one(0x1808, 0)
            against = kind in (6, 9)  # these go down first: against the clock
            hidden = cull == (0x404 if against else 0x405)
            for (px, py), n in seen[kind].items():
                t.colour(f"kind {kind}, corners make triangles, left out {cull:#x}, pixel {px} {py}", (x + px, y + py), (0, 0, 0, 0) if hidden else (20 * n, 255, 0, 255))
    t.one(0x183C, 0), t.one(0x368, 0x1D01)


def points_and_lines(t):
    """Where they lie and how wide they are; points as large as the corner program says, and which part of a point a pixel is."""
    plain(t)
    t.one(0x1FF4, 0x3FFFFF & ~0x20)
    t.cell = (t.cell + 127) // 128 * 128 + 128  # (the last triangles reach two pixels further down)
    top = t.next(128 * 4)[0][1]
    white, black = (255, 255, 255, 255), (0, 0, 0, 0)

    def draw(kind, *corners, more=()):
        t.one(0x1808, kind)
        for x, y in corners:
            for number, v in ((3, (1.0, 1.0, 1.0, 1.0)), *more):
                t.floats(0x1C00 + 16 * number, *v)
            t.floats(0x1C00, x / (WIDE / 2) - 1, 1 - (top + y) / (HIGH / 2), 0, 1)
        t.one(0x1808, 0)

    def seen(name, there, *others):
        for places, want in ((there, white), (others, black)):
            for x, y in places:
                t.colour(f"{name}, pixel {x} {y}", (x, top + y), want)
    draw(2, (0, .5), (6, .5), (8.5, 0), (8.5, 6))
    seen("two lines", [*((x, 0) for x in range(6)), *((8, y) for y in range(6))], (0, 1), (6, 0), (7, 0), (8, 6), (9, 3))
    draw(4, (16, 1.5), (22, 1.5), (28, 1.5))
    seen("a strip of lines", [(x, 1) for x in range(16, 28)], (15, 1), (28, 1), (20, 0), (20, 2))
    draw(3, (32.5, .5), (38.5, .5), (38.5, 6.5), (32.5, 6.5))
    seen("a loop of lines", ((35, 0), (38, 3), (35, 6), (32, 3)), (35, 3), (39, 3))
    draw(2, (40, 0), (47, 7))
    seen("a slope", [(40 + k, k) for k in range(1, 6)], (42, 5), (45, 2))
    t.one(0x3B8, 4 * 8)
    draw(2, (48, 4), (56, 4))
    seen("a line four pixels wide", [(x, y) for x in (48, 51, 55) for y in range(2, 6)], (50, 1), (50, 6), (57, 3))
    t.one(0x3B8, 8)
    t.floats(0x1EE0, 1.0)
    draw(1, (60.5, 1.5), (62.5, 3.5))
    seen("points", ((60, 1), (62, 3)), (61, 1), (60, 2), (62, 2))
    t.floats(0x1EE0, 4.0)
    draw(1, (68, 4))
    seen("a point four pixels wide", [(x, y) for x in range(66, 70) for y in range(2, 6)], (65, 3), (70, 3), (67, 1), (67, 6))
    # a size that is none, or less than a pixel: one pixel
    for n, size in enumerate((NAN, -4.0, 0.0)):
        t.floats(0x1EE0, size)
        draw(1, (100.5 + 8 * n, 2.5))
        seen(f"a point of size {size}", [(100 + 8 * n, 2)], (99 + 8 * n, 2), (101 + 8 * n, 2), (100 + 8 * n, 1), (100 + 8 * n, 3))
    # its size from the corner program
    t.one(0x1FF4, 0x3FFFFF)
    t.corner_program([*PASS[:2], corner(1, a=source(IN, 0, "xxxx"), reads=8, out=6, out_four=True), corner(1, a=source(IN), reads=8, out=7, out_four=True, last=True)])
    draw(1, (75, 4), more=((8, (6.0, 0.0, 0.0, 1.0)),))
    seen("a point six pixels wide", [(x, y) for x in (72, 74, 77) for y in (1, 4, 6)], (71, 4), (78, 4), (74, 0), (74, 7))
    # a coordinate of its own for each pixel of a point, from the left upper corner on (that it begins above is unsettled)
    t.pixel_program([pixel(1, 0, a=pixel_source(PIN), reads=4, last=True)])
    t.one(0x1EE8, 1 | 1 << 8)
    draw(1, (84, 4), more=((8, (4.0, 0.0, 0.0, 1.0)),))
    t.one(0x1EE8, 0)
    for x, y in ((82, 2), (83, 4), (85, 5)):
        t.colour(f"which part of a point pixel {x} {y} is", (x, top + y), ((x - 82 + .5) / 4 * 255, (y - 2 + .5) / 4 * 255, 0, 255), 1)
    draw(1, (92, 4), more=((8, (4.0, 0.0, 1.0, 1.0)),))
    t.colour("the corner's own coordinate, if it isn't asked for", (91, top + 3), (255, 0, 255, 255))


def one_other_target(t):
    """Only one target, and not the first: it gets the program's first colour, by the first one's rules."""
    plain(t)
    t.one(0x370, 0)  # (the others' masks say "nothing")
    for n in range(1, 4):
        at, = t.next()
        t.one(0x220, 1 << n)
        t.box(*at, inputs=((3, (.2, .4, .6, .8)),))
        t.colour(f"target {n} alone", at, (51, 102, 153, 204), target=n)
        t.colour(f"target {n} alone, the first", at, (0, 0, 0, 0))
    t.one(0x370, 0xFFF0)
    t.targets(False)


def numbers_with_a_point(t):
    """Targets and textures of halves: brighter than white and darker than black, mixed, masked; textures of whole floats."""
    plain(t)
    place, pitch = 0x640000, 64 * 8
    t.store(place, [0] * (64 * 16 * 2))
    t.one(0x208, 1 << 8 | 2 << 5 | 11, pitch, place)
    v, w = (2.5, -1.0, 0.1, 100.0), (0.5, 0.25, 7.0, -3.0)
    t.pixel_program([pixel(1, 0, a=pixel_source(PK), constant=v, last=True)])
    for x in (0, 2, 4):
        t.box(x, 0)
    even = (1 + 3 / 2048, 1 + 1 / 2048, 1 + 1.1 / 2048, 1e-6)  # between two halves: to the even one, or the nearest
    t.pixel_program([pixel(1, 0, a=pixel_source(PK), constant=even, last=True)])
    t.box(8, 0)
    t.pixel_program([pixel(1, 0, a=pixel_source(PK), constant=w, last=True)])
    t.one(0x314, 1 << 16 | 1, 1 << 16 | 1), t.one(0x320, 0x80068006), t.one(0x310, 1)
    t.box(2, 0)  # added
    t.one(0x310, 0), t.one(0x324, 1 << 16 | 1 << 24)
    t.box(4, 0)  # red and alpha
    t.one(0x324, 0x01010101)
    t.one(0x208, 1 << 8 | 2 << 5 | 8, WIDE * 4, COLOUR[0])
    half = lambda f: struct.unpack(">e", struct.pack(">e", f))[0]
    t.targets(True)
    t.pixel_program([pixel(0x17, 8, a=pixel_source(PIN), reads=4), *SHOW])
    open_texture(t, place, 26, (64, 16), pitch)
    for x, want in ((0, v), (2, [a + b for a, b in zip(v, w)]), (4, (w[0], v[1], v[2], w[3])), (6, (0.0,) * 4), (8, even)):
        at, = t.next()
        t.box(*at, inputs=((8, ((x + .5) / 64, .5 / 16, 0.0, 1.0)),))
        t.number(f"halves drawn at {x}", at, [half(half(f)) for f in want], 1 if x == 8 else 1000)
    row = [(0.5 * k - 1, 3.0 ** k, -0.125 * k, 1e-5 * k) for k in range(4)]
    for name, number, form, pick in (("four halves", 26, ">4e", lambda p: p), ("four floats", 27, ">4f", lambda p: p), ("one float", 28, ">f", lambda p: [p[0]] * 4), ("two halves", 31, ">2e", lambda p: p[:2] * 2),
                                     ("one of 16 bits", 20, ">H", lambda p: [p[0]] * 4), ("two of 16 bits", 21, ">2H", lambda p: p[:2] * 2)):
        whole = form[-1] == "H"
        stored = [[int(abs(v) * 2000) for v in p] for p in row] if whole else row
        place += 0x4000
        size = struct.calcsize(form)
        t.store_bytes(place, b"".join(struct.pack(form, *p[:size // struct.calcsize(form[0] + form[-1])]) for p in stored) * 4)
        for smooth in (False, True):
            open_texture(t, place, number, (4, 4), 4 * size, how=2 if smooth else 1)
            for x in (0.5, 2.5) if not smooth else (1.0, 2.75):
                at, = t.next()
                t.box(*at, inputs=((8, (x / 4, .5, 0.0, 1.0)),))
                k, part = int(x - .5), x - .5 - int(x - .5)
                read = [struct.unpack(form, struct.pack(form, *p[:size // struct.calcsize(form[0] + form[-1])])) for p in stored]
                full = [pick([v / 65535 if whole else v for v in p]) for p in read]
                want = [a * (1 - part) + b * part for a, b in zip(full[k], full[min(k + 1, 3)])]
                t.number(f"texture of {name}{', smooth' if smooth else ''}, at {x}", at, want, 20)
    # pictures of depths: whether the third coordinate passes the texture's order, and smooth the part of the four that do
    for number, form, most in ((16, lambda f: struct.pack(">I", int(f * 0xFFFFFF) << 8 | 0x77), 0xFFFFFF), (18, lambda f: struct.pack(">H", int(f * 0xFFFF)), 0xFFFF)):
        place += 0x4000
        depths = [int(f * most) / most for f in (.25, .5, .5, .75)]
        t.store_bytes(place, b"".join(map(form, (.25, .5, .5, .75))) * 4)
        for passes in range(8):
            for smooth in (False, True):
                at, = t.next()
                open_texture(t, place, number, (4, 4), 16 if number == 16 else 8, how=2 if smooth else 1, border=0)
                t.one(0x1A08, passes << 28 | 3 << 16 | 3 << 8 | 3)
                far = single(depths[1])
                t.box(*at, inputs=((8, (.25 if smooth else 1.5 / 4, .5, far, 1.0)),))
                a, b = (float(bool(order(passes, far, single(v), 0))) for v in depths[:2])
                t.number(f"depths of kind {number}, order {passes}{', smooth' if smooth else ''}", at, [(a + b) / 2 if smooth else b] * 4, 2)
    for name, number, v, want in (("6, 5 and 5 bits", 15, 40 << 10 | 7 << 5 | 21, (40 / 63, 7 / 31, 21 / 31, 1.0)), ("5, 5, 5 and 1", 23, 9 << 11 | 30 << 6 | 3 << 1, (9 / 31, 30 / 31, 3 / 31, 0.0)),
                                  ("5, 5, 5 and none", 29, 9 << 10 | 30 << 5 | 3, (9 / 31, 30 / 31, 3 / 31, 1.0))):
        place += 0x4000
        t.store_bytes(place, struct.pack(">H", v) * 16)
        open_texture(t, place, number, (4, 4), 8)
        at, = t.next()
        t.box(*at, inputs=((8, (.4, .4, 0.0, 1.0)),))
        t.number(f"texture of {name}", at, want, 4000 if number else 0)
    open_texture(t, TEXTURE, 5, (4, 4), 16)


def clearing_swizzled(t):
    """Part of an 8 x 8 target whose pixels lie as the bits of x and y take turns."""
    plain(t)
    place = 0x6F0000
    t.store(place, [0x01020304] * 64)
    t.one(0x208, 3 << 24 | 3 << 16 | 2 << 8 | 2 << 5 | 8, 64, place)
    t.one(0x8C0, 3 << 16 | 2, 4 << 16 | 1)
    t.one(0x1D90, 0xFF336699), t.one(0x1D94, 0xF0)
    t.one(0x8C0, WIDE << 16, HIGH << 16)
    t.one(0x208, 1 << 8 | 2 << 5 | 8, WIDE * 4, COLOUR[0])
    t.pixel_program([pixel(0x17, 0, a=pixel_source(PIN), reads=4, last=True)])
    open_texture(t, place, 5, (8, 8), 32, swizzled=True)
    for y in range(8):
        for x in range(8):
            at, = t.next()
            t.box(*at, inputs=((8, ((x + .5) / 8, (y + .5) / 8, 0.0, 1.0)),))
            t.colour(f"cleared, pixel {x} {y}", at, (0x33, 0x66, 0x99, 255) if 2 <= x < 5 and 1 <= y < 5 else (2, 3, 4, 1))


def beyond_the_largest(t):
    """No target is larger than 4096 x 4096. A clearing that begins there or further out does nothing, one that reaches there ends there."""
    plain(t)
    flat, tall, pitch = 0x900000, 0x940000, 4096 * 4  # 4096 x 3 and 16 x 4100 pixels; what lies too far right would be in the next line
    t.store(flat, [0x01020304] * (4096 * 3)), t.store(tall + 64 * 4090, [0x01020304] * (16 * 12))
    t.one(0x1D90, 0xFF336699)
    for place, line, wide, high, cut_x, cut_y in ((flat, pitch, (0, 8192), (0, 2), (4200, 100), (0, 2)), (flat, pitch, (0, 8192), (0, 2), (4096, 50), (0, 2)), (flat, pitch, (4096, 60), (0, 2), (0, 8192), (0, 2)),
                                                  (flat, pitch, (0, 8192), (0, 2), (4090, 100), (0, 1)), (tall, 64, (0, 16), (0, 8192), (0, 16), (4097, 2)), (tall, 64, (0, 16), (0, 8192), (3, 2), (4094, 4))):
        t.one(0x208, 1 << 8 | 2 << 5 | 8, line, place)
        t.one(0x200, wide[1] << 16 | wide[0], high[1] << 16 | high[0]), t.one(0x8C0, cut_x[1] << 16 | cut_x[0], cut_y[1] << 16 | cut_y[0])
        t.one(0x1D94, 0xF0)
    t.one(0x200, WIDE << 16, HIGH << 16), t.one(0x8C0, WIDE << 16, HIGH << 16)
    t.one(0x208, 1 << 8 | 2 << 5 | 8, WIDE * 4, COLOUR[0])
    t.pixel_program([pixel(0x17, 0, a=pixel_source(PIN), reads=4, last=True)])
    for name, place, size, line, looks, cleared in (
            ("flat", flat, (4096, 3), pitch, ((0, 0), (3, 1), (104, 1), (120, 2), (4089, 0), (4090, 0), (4095, 0), (0, 1), (93, 1), (4090, 1), (0, 2)), {(4090, 0), (4095, 0)}),
            ("tall", tall + 64 * 4090, (16, 12), 64, ((3, 3), (2, 4), (3, 4), (4, 5), (5, 5), (3, 6), (4, 7), (3, 8), (0, 8)), {(3, 4), (4, 5)})):
        open_texture(t, place, 5, size, line)
        for x, y in looks:
            at, = t.next()
            t.box(*at, inputs=((8, ((x + .5) / size[0], (y + .5) / size[1], 0.0, 1.0)),))
            t.colour(f"cleared beyond the largest, {name}, pixel {x} {y}", at, (0x33, 0x66, 0x99, 255) if (x, y) in cleared else (2, 3, 4, 1))


def lines_longer_than_their_pitch(t):
    """Scaling in 2D: a line that begins before a target and ends in it, while the way to the next line is shorter. A card that has the target must hear of it."""
    plain(t)
    place, source_at = 0xA00000, 0xA10000
    t.store(source_at, [0xFFAA5500] * 64)
    t.one(0x200, 64 << 16, 2 << 16), t.one(0x8C0, 64 << 16, 2 << 16)
    t.one(0x208, 1 << 8 | 2 << 5 | 8, 256, place), t.one(0x1D90, 0xFF336699), t.one(0x1D94, 0xF0)
    t.one(0x200, WIDE << 16, HIGH << 16), t.one(0x8C0, WIDE << 16, HIGH << 16)
    t.one(0x208, 1 << 8 | 2 << 5 | 8, WIDE * 4, COLOUR[0])
    flat, scaled = 3 << 13, 6 << 13  # the units: a flat target, and pictures scaled into it
    t.one(flat | 0x184, 0xFEED0000, 0xFEED0000), t.one(flat | 0x300, 0xA, 64 << 16 | 64, 0, place - 128)
    t.one(scaled | 0x184, 0xFEED0000), t.one(scaled | 0x198, 0x313371C3), t.one(scaled | 0x300, 3, 3, 0, 1 << 16 | 64, 0, 1 << 16 | 64, 1 << 20, 1 << 20)
    t.one(scaled | 0x400, 1 << 16 | 64, 2 << 16 | 64, source_at, 0)
    t.pixel_program([pixel(0x17, 0, a=pixel_source(PIN), reads=4, last=True)])
    open_texture(t, place, 5, (64, 2), 256)
    for x, y in ((0, 0), (31, 0), (32, 0), (63, 0), (0, 1)):
        at, = t.next()
        t.box(*at, inputs=((8, ((x + .5) / 64, (y + .5) / 2, 0.0, 1.0)),))
        t.colour(f"a line longer than its pitch, pixel {x} {y}", at, (0xAA, 0x55, 0, 255) if y == 0 and x < 32 else (0x33, 0x66, 0x99, 255))


def edges_of_memory(t):
    """A pixel program that ends with the last byte of the graphics memory."""
    t.targets(False)
    t.corner_program(PASS)
    for spare in (0, 16, 48):
        words = [pixel(1, 0, a=pixel_source(PK), constant=(0.0, 1.0, 1.0, 1.0)), pixel(1, 0, a=pixel_source(PIN), reads=1, mask=1, last=True)]
        t.pixel_program(words, LOCAL_SIZE - 48 - spare)
        at, = t.next()
        t.box(*at, inputs=((3, (0.2, 0.0, 0.0, 0.0)),))
        t.colour(f"a program {spare} bytes before the end of memory", at, (51, 255, 255, 255))


def too_many_turns(t):
    """Nine loops in each other of 128 turns each. Counted in 64 bits, so many instructions come round to a single one: nobody can draw this, and a card must not try."""
    plain(t)
    words = []
    for idle in (0, 126, *[125] * 7):
        words += [[0x3E << 24, 0, 0, 0]] * idle + [None]
    end = 4 * (len(words) + 2)
    words = [w or [3 << 24, ALWAYS << 18 | swizzle("xyzw", True) << 21, 1 << 31 | 128 << 2, end] for w in words]
    t.pixel_program([*words, pixel(3, 0, a=pixel_source(REG), b=pixel_source(PIN), reads=1), pixel(1, 0, a=pixel_source(REG), last=True)])
    at, = t.next()
    t.box(*at, inputs=((3, (1.0, 1.0, 1.0, 1.0)),))
    t.colour("a drawing without an end", at, (0, 0, 0, 0))


def many_numbers(t):
    """A pixel program with 4,090 numbers of its own: more than the block of 64 KiB that most cards have for them."""
    plain(t)
    t.pixel_program([pixel(1, 0, a=pixel_source(PK), constant=(.2, .4, .6, .8))] * 4089 + [pixel(1, 0, a=pixel_source(PK), constant=(1.0, 0.0, 1.0, 1.0), last=True)])
    at, = t.next()
    t.box(*at)
    t.colour("a program with many numbers", at, (255, 0, 255, 255))


PARTS = (corner_operations, pixel_operations, pixel_packing, conditions, stencil_and_depth, mixing, textures, corners, points_and_lines, one_other_target, numbers_with_a_point,
         clearing_swizzled, beyond_the_largest, lines_longer_than_their_pitch, edges_of_memory)


def make(loose=0, parts=PARTS):
    t = Table(loose)
    for m in (0x194, 0x198, 0x18C):
        t.one(m, 0xFEED0000)
    t.one(0x1B4, 0xFEED0000, 0xFEED0000)
    t.one(0x208, 1 << 8 | 2 << 5 | 8, WIDE * 4, COLOUR[0], DEPTH, COLOUR[1], WIDE * 4)
    t.one(0x280, WIDE * 4, WIDE * 4, COLOUR[2], COLOUR[3])
    t.one(0x22C, WIDE * 4)
    t.one(0x370, 0xFFF0)
    t.one(0x200, WIDE << 16, HIGH << 16), t.one(0x8C0, WIDE << 16, HIGH << 16), t.one(0xA00, WIDE << 16, HIGH << 16)
    t.floats(0xA20, WIDE / 2, HIGH / 2, .5, 0, WIDE / 2, -HIGH / 2, .5, 0)
    t.floats(0x394, 0, 1)
    t.one(0xA6C, 0x207, 0, 0)
    t.one(0x1FF4, 0x3FFFFF)
    t.one(0x1D78, 1)
    for place in COLOUR:
        t.store(place, [0] * (WIDE * HIGH))
    t.store(DEPTH, [0xFFFFFF00] * (WIDE * HIGH))
    for part in parts:
        part(t)
    for place in (*COLOUR, DEPTH):
        t.words += [3, place, WIDE * HIGH]
    t.words.append(0)
    return t, struct.pack(f">{len(t.words)}I", *t.words)


def check(t, result, close=1.0):
    """What is wrong, as lines of text. close: how many times as far off numbers may be (graphics cards round the harder operations)."""
    size = WIDE * HIGH * 4
    if len(result) != 5 * size:
        return [f"{len(result)} bytes came back, not {5 * size}"]
    pictures, wrong = [struct.unpack(f">{WIDE * HIGH}I", result[k * size:(k + 1) * size]) for k in range(5)], []
    for name, (x, y), want, allow in t.numbers:
        for n in range(4):  # each of the four pixels
            at = (y + (n >> 1)) * WIDE + x + (n & 1)
            got = []
            for k in range(4):
                p = pictures[k][at]  # alpha, red, green, blue; red has the number's lowest byte
                got.append(struct.unpack(">f", struct.pack(">I", p & 0xFF00FF00 | p >> 16 & 255 | (p & 255) << 16))[0])
            if name == "where the pixel is":
                want = [x + (n & 1) + .5, y + (n >> 1) + .5, .5, 1.0]
            for k, (a, b) in enumerate(zip(got, want)):
                room = allow[k] if isinstance(allow, list) else allow
                if room != room:
                    continue
                same = a == b or (a != a and b != b) or (not math.isinf(b) and abs(a - b) <= room * close * 1e-6 * (1 + abs(b)))
                if not same:
                    wrong.append(f"{name}: {'xyzw'[k]} is {a}, not {b}")
                    break
            else:
                continue
            break
    for name, target, x, y, want, allow in t.pixels:
        p = pictures[target][y * WIDE + x]
        got = (p >> 16 & 255, p >> 8 & 255, p & 255, p >> 24)
        if any(w is not None and abs(g - w) > allow + (0.51 if allow else 0) for g, w in zip(got, want)):
            wrong.append(f"{name}: {got}, not {tuple(w if w is None else round(w, 1) for w in want)}")
    for name, x, y, stencil, *depth in t.depths:
        p = pictures[4][y * WIDE + x]
        if stencil is not None and p & 255 != stencil:
            wrong.append(f"{name}: {p & 255}, not {stencil}")
        if depth and abs((p >> 8) / 0xFFFFFF - depth[0]) > 2e-7 * close:
            wrong.append(f"{name}: {(p >> 8) / 0xFFFFFF}, not {depth[0]}")
    return wrong


def run(command, folder, close=1.0, timeout=300, parts=PARTS):
    """Draws the whole table: command is ps3_run and its program, list.elf; more options may follow. Gives what is wrong, and what it said."""
    table, data = make(parts=parts)
    folder = pathlib.Path(folder)
    (folder / "list").write_bytes(data)
    r = subprocess.run([*map(str, command), "--folder", f"/dev_hdd0={folder}"], capture_output=True, timeout=timeout)
    said = r.stdout.decode() + r.stderr.decode()
    result = folder / "result"
    return check(table, result.read_bytes() if result.is_file() else b"", close), said, len(table.numbers) + len(table.pixels) + len(table.depths)


if __name__ == "__main__":
    if len(sys.argv) < 3 or "--help" in sys.argv:
        sys.exit(__doc__)
    with tempfile.TemporaryDirectory() as t:
        found, text, cases = run(sys.argv[1:], t, 300 if "--card" in sys.argv else 1)
    print(text[-1500:], *found[:60], f"{cases} cases, {len(found)} wrong", sep="\n")
    sys.exit(bool(found))
