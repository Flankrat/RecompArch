#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes what recomparch_nes_test works on: cartridges and damaged files.

    python tools/nes_test/make_tests.py <out.inc> [--seeds N...]

The cartridges are .nes files for boards that switch their program in banks of 2 to 32 KB, full of
instructions that mean nothing but often switch banks, also the one they are in. Nothing in them comes
from a game.
"""

import argparse
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from m6502 import emit_blocks, isa  # noqa: E402
from nes import nes_file  # noqa: E402
from nes.cartridge import Cartridge  # noqa: E402

FILL = 0x60  # RTS: nothing goes on there
# mapper -> (bank size, how many)
BOARDS = {0: (0x8000, 1), 2: (0x4000, 4), 4: (0x2000, 8), 7: (0x8000, 3), 31: (0x1000, 16)}
CALM = [i.op for i in isa.TABLE if i.flow == "next"]
LEAVING = [i.op for i in isa.TABLE if i.flow in ("jump", "call", "branch", "ret", "computed", "break")]


def switch(rng, mapper, banks):
    """A piece of program that chooses a bank."""
    n = rng.randrange(banks)
    if mapper == 31:
        return [0xA9, n, 0x8D, 0xF8 + rng.randrange(8), 0x5F]
    if mapper == 4:
        return [0xA2, rng.choice((6, 7, 0x46, 0x47)), 0x8E, 0x00, 0x80, 0xA9, n, 0x8D, 0x01, 0x80]
    return [0xA9, n, 0x8D, rng.randrange(256), rng.randrange(0x80, 0x100)]


def program(rng, base, mapper, banks, others):
    """About 40 instructions at address `base`; returns (bytes, where they start). others: addresses worth jumping to"""
    data, starts = [], []
    for _ in range(40):
        starts.append(len(data))
        kind = rng.randrange(10)
        if kind == 0 and mapper not in (0, 305):
            data += switch(rng, mapper, banks)
            continue
        insn = isa.TABLE[rng.choice(LEAVING if kind < 4 else CALM)]
        tail = [rng.randrange(256) for _ in range(insn.length - 1)]
        if insn.mode == "rel":
            tail = [rng.randrange(-30, 30) & 0xFF]
        elif insn.flow in ("jump", "call"):
            to = rng.choice(others) if rng.randrange(2) else base + rng.randrange(0x60)
            tail = [to & 0xFF, to >> 8 & 0xFF]
        data += [insn.op] + tail
    return data + [0x4C, base & 0xFF, base >> 8], starts


def header_of(prg, mapper):
    new = [0x08, mapper >> 8] if mapper > 0xFF else [0, 0]  # NES 2.0 has room for higher numbers
    return b"NES\x1a" + bytes([len(prg) // 0x4000, 0, (mapper & 15) << 4, mapper & 0xF0 | new[0], new[1]]) + bytes(7)


def small_banks(rng):
    """Like cartridge(), for board 305: 2 KB banks, the first one shown last. Cartridge takes 4 KB for boards it
    doesn't know, so half of these programs are compiled over a border behind which the console shows
    another bank than the file: m6502_block_fits has to notice it."""
    size = 0x800
    prg = bytearray([FILL]) * (16 * size)
    plan = [(bank, 0x8000 + (15 - bank) * size, rng.randrange(0x100, 0x400)) for bank in range(16)]
    plan += [(bank, first, size - rng.randrange(0x10, 0x50)) for bank, first, _ in plan if bank & 1 and bank < 15]
    others = [first + at for _, first, at in plan]
    pieces, notes = [], []
    for bank, first, at in plan:
        data, starts = program(rng, first + at, 305, 16, others)
        place = bank * size + at
        prg[place:place + len(data)] = bytes(data)
        pieces.append((place, data))
        notes += [(place - first - at, first + at + s) for s in starts]
    vectors = [0x00, 0x03, others[0] & 0xFF, others[0] >> 8, 0x00, 0x03]
    prg[size - 6:size] = bytes(vectors)
    pieces.append((size - 6, vectors))
    return header_of(prg, 305), bytes(prg), pieces, notes


def cartridge(rng, mapper):
    """(the .nes file's header, its program, the pieces it is made of, [(shift, address)] worth starting at)"""
    unit, banks = BOARDS[mapper]
    prg = bytearray([FILL]) * (unit * banks)
    slots = max(1, 0x8000 // unit)
    # every bank holds a program for each of two addresses it can be mapped at
    plan = []
    for bank in range(banks):
        windows = rng.sample(range(slots), min(2, slots)) if bank < banks - 1 else sorted({0, slots - 1})
        for k, w in enumerate(windows):
            at = rng.randrange(0x10, 0x200) + k * 0x400
            if k == 1 and unit > 0x2000:
                at = 0x2000 - 0x30  # across a border inside the bank
            plan.append((bank, 0x8000 + w * unit, at))
    others = [first + at for _, first, at in plan]
    pieces, notes = [], []
    for bank, first, at in plan:
        data, starts = program(rng, first + at, mapper, banks, others)
        prg[bank * unit + at:bank * unit + at + len(data)] = bytes(data)
        pieces.append((bank * unit + at, data))
        notes += [(bank * unit - first, first + at + s) for s in starts]
    # one program runs over the end of its bank
    data, starts = program(rng, 0x8000 + unit - 0x20, mapper, banks, others)
    data = data[:0x20]
    prg[unit - 0x20:unit] = bytes(data)
    pieces.append((unit - 0x20, data))
    notes += [(-0x8000, 0x8000 + unit - 0x20 + s) for s in starts if s < 0x20 and unit < 0x8000]
    for bank in range(banks):  # every bank ends with the vectors
        end = (bank + 1) * unit - 6
        vectors = [0x00, 0x03, others[-1] & 0xFF, others[-1] >> 8, 0x00, 0x03]
        prg[end:end + 6] = bytes(vectors)
        pieces.append((end, vectors))
    return header_of(prg, mapper), bytes(prg), pieces, notes


def numbers(values):
    return ",".join(map(str, values))


def cartridges(seeds, out):
    rows, total = [], 0
    for n, (seed, mapper) in enumerate((s, m) for s in seeds for m in [*BOARDS, 305]):
        rng = random.Random(seed * 100 + mapper)
        header, prg, pieces, notes = small_banks(rng) if mapper == 305 else cartridge(rng, mapper)
        cart = Cartridge(nes_file.read(header + prg))
        # half of what was made is told to the recompiler, as a list of missed code would; the rest it
        # finds by itself or not at all
        known = [e for k, e in enumerate(notes) if k % 2 == 0]
        text, code = emit_blocks.emit_code(cart, cart.entries() + known, "c%d" % n, 60, cart.bank)
        total += len(code.insns)
        out.append(text)
        out.append("static const uint8_t c%d_header[16] = {%s};" % (n, numbers(header)))
        for k, (_, data) in enumerate(pieces):
            out.append("static const uint8_t c%d_piece%d[] = {%s};" % (n, k, numbers(data)))
        out.append("static const TestPiece c%d_pieces[] = {%s};" % (
            n, ", ".join("{0x%X, c%d_piece%d, %d}" % (at, n, k, len(d)) for k, (at, d) in enumerate(pieces))))
        out.append("static const TestStart c%d_starts[] = {%s};" % (
            n, ", ".join("{0x%X, 0x%X}" % (a, a + s) for s, a in notes if 0 <= a + s < len(prg))))
        rows.append("{%d, c%d_header, 0x%X, c%d_pieces, %d, c%d_starts, sizeof(c%d_starts) / sizeof(TestStart), c%d_blocks, "
                    "sizeof(c%d_blocks) / sizeof(M6502Block)}" % (mapper, n, len(prg), n, len(pieces), n, n, n, n))
    out.append("static const TestCartridge cartridges[] = {\n%s};" % ",\n".join(rows))
    return len(rows), total


def body(kind, size):
    """What stands behind a test file's header; TestFiles in main.cpp makes the same."""
    return bytes(size) if kind == 0 else bytes((k * 31 + (k >> 8)) & 0xFF for k in range(size))


def file_cases():
    """(header, size of the rest, kind of the rest)"""
    def h(prg=1, chr_=1, b6=0, b7=0, b8=0, b9=0, b10=0, b11=0, b12=0, b13=0, b14=0, b15=0, magic=b"NES\x1a"):
        return magic + bytes([prg, chr_, b6, b7, b8, b9, b10, b11, b12, b13, b14, b15])
    one = 0x6000
    cases = [(h(), one + d, 1) for d in (0, -1, 1, -one, 0x1FFF, 0x2000, 128)]
    cases += [(h()[:n], 0, 1) for n in (0, 3, 4, 15)] + [(h(), one, 0)]
    cases += [(h(magic=m), one, 1) for m in (b"NES\x00", b"NES ", b"FDS\x1a", b"UNIF", b"NESM", b"\x00\x00\x00\x00", b"PK\x03\x04")]
    cases += [(h(prg=0), one, 1), (h(prg=255, chr_=255), one, 1), (h(chr_=0), 0x4000, 1), (h(b6=4), one, 1), (h(b6=4), one + 512, 1)]
    cases += [(h(b6=b), one, 1) for b in range(0, 256, 13) if not b & 4]
    # old tools' names over the second half; and a stray byte at the end
    cases += [(b"NES\x1a\x01\x01\x10DiskDude!", one, 1), (h(b6=0x10, b7=0x40, b15=1), one, 1), (h(b6=0x10, b7=0x44), one, 1)]
    cases += [(h(b6=0x12, b7=0x40, b8=2, b9=1), one, 1), (h(b7=2), one + 0x2020, 1), (h(b7=1), one, 1), (h(b7=3), one, 1)]
    # NES 2.0
    new = dict(b7=0x08)
    cases += [(h(**new, b8=0x31, b10=0x70, b11=0x07, b12=1, b15=0x2A), one, 1), (h(**new, b10=0xFF, b11=0xFF, b12=3), one, 1)]
    cases += [(h(prg=e << 2 | m, chr_=0, **new, b9=0x0F), size, 1) for e, m, size in (
        (14, 0, 0x4000), (13, 1, 0x6000), (13, 1, 0x5FFF), (0, 0, 1), (4, 0, 16), (63, 3, 1), (26, 0, 100), (26, 1, 100), (33, 0, 100))]
    cases += [(h(prg=1, chr_=13 << 2, **new, b9=0xF0), one, 1), (h(prg=0, chr_=0, **new, b9=0x01), 100, 1)]
    cases += [(h(b7=0x0B, b13=0x05), one, 1), (h(b7=0x0B, b13=0xF6), one, 1), (h(**new, b14=1), one + 0x4000, 1), (h(**new, b14=4), one + 0x4000, 1)]
    rng = random.Random(2)
    for _ in range(150):  # headers of any kind, and sizes that often fit them
        b = [rng.randrange(256) if rng.randrange(3) == 0 else 0 for _ in range(12)]
        b[0], b[1] = rng.randrange(4), rng.randrange(4)
        cases.append((b"NES\x1a" + bytes(b), 512 * (b[2] >> 2 & 1) + 0x4000 * b[0] + 0x2000 * b[1] + rng.choice((0, 0, 0, -1, 7, 0x2000)), 1))
    return [(head, max(0, size), kind) for head, size, kind in cases]


FIELDS = ("version", "mapper", "submapper", "misc", "extra", "prg_ram", "prg_save_ram", "chr_ram", "chr_save_ram", "mirroring",
          "battery", "console", "timing", "expansion")


def files(out):
    rows = []
    for head, size, kind in file_cases():
        try:
            f, result = nes_file.read(head + body(kind, size)), nes_file.OK
            said = [len(f.trainer), len(f.prg), len(f.chr)] + [getattr(f, name) for name in FIELDS]
        except nes_file.BadFile as e:
            result, said = e.result, [0] * (3 + len(FIELDS))
        rows.append("{{%s}, %d, %d, %d, %d, {%s}}" % (numbers(head.ljust(16, b"\0")), len(head), size, kind, result, numbers(said)))
    out.append("static const TestFile files[] = {\n%s};" % ",\n".join(rows))
    return len(rows)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out")
    ap.add_argument("--seeds", type=int, nargs="+", default=[1, 2, 3])
    a = ap.parse_args()
    out = ["/* Made by tools/nes_test/make_tests.py */"]
    carts, total = cartridges(a.seeds, out)
    n = files(out)
    Path(a.out).write_text("\n".join(out) + "\n", encoding="utf-8", newline="\n")
    print("NES tests: %d cartridges, %d instructions recompiled, %d files -> %s" % (carts, total, n, a.out))


if __name__ == "__main__":
    main()
