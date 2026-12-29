#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Writes what tools/snes/cartridge.py says about made-up cartridges, for recomparch_snes_test to compare
runtime/snes/snes_cartridge.c with.

    python tools/snes_test/make_tests.py <out.inc> [--seed N]

A cartridge here is a recipe of a few numbers (make() below, Make() in main.cpp): empty memory but for the header
and a few marks. Nothing in them comes from a game.
"""

import argparse
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from snes import cartridge  # noqa: E402

SIZES = (0x8000, 0x10000, 0x18000, 0x40000, 0xC0000, 0x140000, 0x280000, 0x400000, 0x600000)


def make(skip, size, at, fields):
    """fields: (place in the header, value) pairs."""
    rom = bytearray((k >> 8 ^ k >> 16) & 0xFF for k in range(0, 0x10000)) * (size + 0xFFFF >> 16)
    del rom[size:]
    for place, value in fields:
        rom[at + place] = value
    return bytes(skip) + rom


def recipes(rng):
    for n in range(72):
        wiring = rng.choice((0, 1, 2))
        size = 0x600000 if wiring == 2 else rng.choice(SIZES[wiring:-1])
        at = cartridge.HEADER[wiring]
        f = {k: rng.choice((0x20, 0x41, 0x5A)) for k in range(21)}
        f.update({-1: rng.choice((0, 1, 2, 16, 77)), 0x15: (0x20, 0x21, 0x25)[wiring] | rng.choice((0, 16)), 0x16: rng.choice((0, 1, 2, 2, 3, 0x13, 0x15, 0x25, 0x35, 0x43, 0x55, 0xE3, 0xF5, 0xF3)),
                  0x17: 9, 0x18: rng.randrange(8), 0x19: rng.randrange(20), 0x1A: 0, 0x1B: rng.randrange(3), 0x3C: 0, 0x3D: 0x80})
        start = -(at & 0x7FFF)                       # the program's first byte
        f[start] = rng.choice(cartridge.STARTS)
        fault = n % 9
        if fault == 1:
            f[0x3D] = 0x10                           # starts outside of the cartridge
        elif fault == 2:
            f[start] = 0xFF
        elif fault == 3:
            f[0x15] = f[0x16] = 0xFF                 # fields left empty
        f.update({0x1C: 0xFF, 0x1D: 0xFF, 0x1E: 0, 0x1F: 0})
        rom = make(0, size, at, f.items())
        total = cartridge.total(rom)
        if fault != 4:                               # (4: a wrong checksum)
            f.update({0x1C: ~total & 0xFF, 0x1D: ~total >> 8 & 0xFF, 0x1E: total & 0xFF, 0x1F: total >> 8 & 0xFF})
        yield 512 * (n % 2), size, at, sorted(f.items())


def superfx_recipes():
    """Super FX cartridges (and FX3 ones, which are refused as "other"): kinds, sizes and the chip's RAM size at 00FFBD
    vary. Their own random numbers, so that the recipes above stay as they were."""
    rng = random.Random(77)
    for n in range(24):
        size = rng.choice((0x40000, 0x100000, 0x80000, 0x200000, 0x400000))   # powers of two: others are refused (known())
        f = {k: 0x41 for k in range(21)}
        f.update({-3: rng.choice((0, 1, 2, 3, 5, 6, 7, 8, 0xFF)), 0x15: 0x20, 0x16: rng.choice((0x13, 0x14, 0x15, 0x1A, 0x17, 0x18)),
                  0x17: 9, 0x18: rng.randrange(8), 0x19: 1, 0x1A: 0x33, 0x1B: 0, 0x3C: 0, 0x3D: 0x80, -0x7FC0: 0x78})
        f.update({0x1C: 0xFF, 0x1D: 0xFF, 0x1E: 0, 0x1F: 0})
        yield 512 * (n % 2), size, 0x7FC0, sorted(f.items())


SA1_CARTRIDGES = 22                                  # the last six are 1.5 and 3 MB, two chips each


def sa1_recipes():
    """SA-1 cartridges (map byte 23; kinds 33 to 36): sizes and BW-RAM sizes vary. Their own random numbers, as above."""
    rng = random.Random(78)
    for n in range(SA1_CARTRIDGES):
        size = rng.choice((0x80000, 0x100000, 0x200000, 0x400000, 0x8000)) if n < 16 else (0x180000, 0x300000)[n % 2]
        f = {k: 0x41 for k in range(21)}
        f.update({0x15: 0x23, 0x16: rng.choice((0x33, 0x34, 0x35, 0x36)), 0x17: 9, 0x18: rng.randrange(9), 0x19: 1, 0x1A: 0x33,
                  0x1B: 0, 0x3C: 0, 0x3D: 0x80, -0x7FC0: 0x78})
        f.update({0x1C: 0xFF, 0x1D: 0xFF, 0x1E: 0, 0x1F: 0})
        yield 512 * (n % 2), size, 0x7FC0, sorted(f.items())


CHIP_CARTRIDGES = 36


def chip_recipes():
    """S-DD1 (kinds 43, 45), SPC7110 (F5, and F9 with its clock) and OBC1 (25) cartridges, twelve each: sizes of one chip and of two,
    RAM or none. Their own random numbers, as above."""
    rng = random.Random(79)
    for n in range(CHIP_CARTRIDGES):
        hirom = n % 3 == 1
        size = rng.choice(((0x100000, 0x400000, 0x600000, 0x180000), (0x200000, 0x300000, 0x500000, 0x600000), (0x100000, 0x200000))[n % 3])
        at = cartridge.HEADER[1 if hirom else 0]
        f = {k: 0x41 for k in range(21)}
        f.update({-1: 0, 0x15: (0x32, 0x3A, 0x30)[n % 3], 0x16: rng.choice(((0x43, 0x45), (0xF5, 0xF9), (0x25,))[n % 3]), 0x17: 9,
                  0x18: rng.choice((0, 3, 3, 5)), 0x19: 0, 0x1A: 0x33, 0x1B: 0, 0x3C: 0, 0x3D: 0x80, -(at & 0x7FFF): 0x78})
        f.update({0x1C: 0xFF, 0x1D: 0xFF, 0x1E: 0, 0x1F: 0})
        yield 512 * (n % 2), size, at, sorted(f.items())


LIKED, PLAIN = 0x78, 0xEA                            # a first instruction that counts for a header, one that says nothing


def header(wiring, first=PLAIN, mode=0, pair=False, title=b" " * 21, reset=0x8000):
    """The fields that are judged, by their place in the file. Without arguments: 1 point, not enough for a game."""
    at = cartridge.HEADER[wiring]
    f = dict(enumerate(title.ljust(21, b"\0"), at))
    f.update({at + 0x15: mode, at + 0x1C: 0xFF if pair else 1, at + 0x1D: 0xFF if pair else 1, at + 0x1E: 0, at + 0x1F: 0,
              at + 0x3C: reset & 0xFF, at + 0x3D: reset >> 8})
    f[at & ~0x7FFF | reset & 0x7FFF] = first
    return f


def contests():
    """Files in which two places could hold the header, or a header is cut off: which wiring is right (None: no game),
    written down by hand, so that a rule that is missing in C and in Python is noticed too."""
    lo, hi, ex, none = 0, 1, 2, b""
    weak = header(hi)                                # 3 points, for its title
    yield lo, 0x10000, header(lo, LIKED, 0xFF, True), header(hi, LIKED, 0x21)              # the checksum pair decides
    for first in (0x00, 0x02, 0xDB, 0xFF):           # nothing starts like that, however good the rest looks
        yield hi, 0x10000, header(lo, first, 0x20, True), weak
        yield None, 0x8000, header(lo, first, 0x20, True), {}
    for first in cartridge.STARTS:
        yield lo, 0x10000, header(lo, first, title=none), weak
    for wiring, mode in ((lo, 0x20), (lo, 0x22), (lo, 0x23), (lo, 0x30), (hi, 0x21), (hi, 0x2A), (hi, 0x3A)):
        yield wiring, 0x10000, header(wiring, mode=mode, title=none), header(1 - wiring)
    for mode in (0x21, 0x24, 0x25, 0x2A):            # not LoROM's
        yield hi, 0x10000, header(lo, mode=mode, title=none), weak
    yield hi, 0x10000, header(lo, LIKED, 0x20, True, reset=0x7FFF), weak                   # starts outside of the cartridge
    yield lo, 0x8000, header(lo), {}                 # a title alone is enough
    for title in (b" " * 20, b"\x1F" + b" " * 20, b" " * 20 + b"\x7F", b" " * 20 + b"\xFF"):
        yield None, 0x8000, header(lo, title=title), {}
    yield hi, 0x10000, header(lo, LIKED, 0x20), header(hi, LIKED, 0x21)                    # equally good: the later one
    yield ex, 0x600000, header(hi, LIKED, 0x21, True), header(ex, LIKED, 0x25, True)
    yield ex, 0x410000, header(hi), header(ex)
    yield lo, 0xFFFF, header(lo), header(hi, LIKED, 0x21, True)                            # the file ends inside the better one
    yield lo, 0xFFE0, header(lo), header(hi, LIKED, 0x21, True)
    yield lo, 0x40FFFF, header(lo), header(ex, LIKED, 0x25, True)
    for size in (0x8400, 0x8800, 0x18C00, 0x100000):                                       # with a copier's 512 bytes in front
        yield lo, size, header(lo, LIKED, 0x20), {}


def contest_recipes():
    for n, (want, size, one, other) in enumerate(contests()):
        fields = sorted((k, v) for k, v in {**one, **other}.items() if k < size)
        for skip in (0, 512) if size % 1024 == 0 else (0,):
            cart = cartridge.read(make(skip, size, 0, fields))
            if (cart and cart.map) != want or cart and (cart.skip, len(cart.rom)) != (skip, size):
                sys.exit("make_tests.py: contest %d isn't read as it should be" % n)
            yield skip, size, 0, fields


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out")
    ap.add_argument("--seed", type=int, default=5)
    a = ap.parse_args()
    rng = random.Random(a.seed)
    out, table, good = ["/* Made by tools/snes_test/make_tests.py */"], [], 0
    made = [*recipes(rng), *contest_recipes()]
    many = set(range(72)) | set(range(len(made), len(made) + 24 + SA1_CARTRIDGES + CHIP_CARTRIDGES))      # the random ones and those with a chip: 200 places
    for n, (skip, size, at, fields) in enumerate([*made, *superfx_recipes(), *sa1_recipes(), *chip_recipes()]):
        cart = cartridge.read(make(skip, size, at, fields))
        out.append("static const int f%d[] = {%s};" % (n, ", ".join("%d, %d" % f for f in fields)))
        places = []
        if cart:
            good += 1
            for _ in range(200 if n in many else 8):
                address = rng.randrange(1 << 24)
                kind, offset = cart.place(address) or ("", 0)
                places.append("{0x%X, %d, 0x%X}" % (address, ("", "rom", "ram").index(kind), offset))
        out.append("static const Place p%d[] = {%s};" % (n, ", ".join(places) or "{0, 0, 0}"))
        told = (cart.map, cartridge.CHIPS.index(cart.chip), cart.ram_size, cart.battery, cart.fast, cart.pal, cart.checksum_ok, cart.reset) if cart else (0,) * 8
        table.append('{%d, %d, 0x%X, f%d, %d, %d, {%s}, "%s", p%d, %d}' % (skip, size, at, n, len(fields), cart is not None, ", ".join("%d" % v for v in told),
                                                                          cart.title if cart else "", n, len(places)))
    out.append("static const Recipe recipes[] = {\n%s};" % ",\n".join(table))
    Path(a.out).write_text("\n".join(out) + "\n", encoding="utf-8", newline="\n")
    print("SNES cartridges: %d made up, %d of them read -> %s" % (len(table), good, a.out))


if __name__ == "__main__":
    main()
