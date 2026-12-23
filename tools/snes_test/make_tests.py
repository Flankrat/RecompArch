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
        whole = 1 << (size - 1).bit_length()
        total = sum(rom) if whole == size else sum(rom[cartridge.wrap(k, size)] for k in range(whole))
        if fault != 4:                               # (4: a wrong checksum)
            f.update({0x1C: ~total & 0xFF, 0x1D: ~total >> 8 & 0xFF, 0x1E: total & 0xFF, 0x1F: total >> 8 & 0xFF})
        yield 512 * (n % 2), size, at, sorted(f.items())


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out")
    ap.add_argument("--seed", type=int, default=5)
    a = ap.parse_args()
    rng = random.Random(a.seed)
    out, table, good = ["/* Made by tools/snes_test/make_tests.py */"], [], 0
    for n, (skip, size, at, fields) in enumerate(recipes(rng)):
        cart = cartridge.read(make(skip, size, at, fields))
        out.append("static const int f%d[] = {%s};" % (n, ", ".join("%d, %d" % f for f in fields)))
        places = []
        if cart:
            good += 1
            for _ in range(200):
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
