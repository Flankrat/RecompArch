#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Writes recomparch_ws_family_test's game (a made-up cartridge of ours) as C++ text, and its recompiled code.

    python tools/ws_test/make_family.py <out.inc> <folder for the library's C files>

The game: SRAM word 0 + 1 at every start; then in every picture (it sleeps in between) SRAM 4 = the buttons, 8 = a routine only an
address in memory leads to (hidden from the recompiler), and, if the byte `busy` of the file is not 0, SRAM 10h to 7FFFh = the
low byte of a counter. The picture: green, with the tile in the upper left corner red; without colours, black with a white one.
Channel 1 makes a tone. The cartridge has 32 KB of memory."""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
from ws import recompile  # noqa: E402

SEGMENT = 0xE000   # the program's; bank 2 of 4


def word(v):
    return (v & 0xFFFF).to_bytes(2, "little")


class Program:
    def __init__(self):
        self.code, self.labels, self.near = bytearray(), {}, []

    def b(self, *parts):
        for p in parts:
            self.code += bytes([p]) if isinstance(p, int) else p
        return self

    def label(self, name):
        self.labels[name] = len(self.code)

    def jump(self, op, name):   # one byte of distance
        self.b(op, 0)
        self.near.append((len(self.code), name))

    def out8(self, port, v):
        self.b(0xB0, v, 0xE6, port)

    def out16(self, port, v):
        self.b(0xB8, word(v), 0xE7, port)

    def store(self, at, v):   # mov word [at], v
        self.b(0xC7, 0x06, word(at), word(v))

    def fill(self, at, v, words):   # mov di, ax, cx; rep stosw
        self.b(0xBF, word(at), 0xB8, word(v), 0xB9, word(words), 0xF3, 0xAB)

    def done(self):
        for at, name in self.near:
            d = self.labels[name] - at
            assert -128 <= d < 128, name
            self.code[at - 1] = d & 255
        return bytes(self.code)


def cartridge(colour=True, upright=False, save_type=1, second=False):
    """(the file, where its `busy` byte is, the hidden routine's line in the list of missed code)"""
    p, hidden, busy = Program(), 0x4321, 0x2F000
    p.b(0xFA, 0xFC, 0xB8, word(0), 0x8E, 0xD8, 0x8E, 0xC0, 0x8E, 0xD0, 0xBC, word(0x2000))   # cli, cld, DS = ES = SS = 0, SP
    if colour:
        p.out8(0x60, 0x80)
        p.store(0xFE02, 0x0F0), p.store(0xFE22, 0xF00)   # colour 1 of palette 0: green, of palette 1: red
        p.out8(0x01, 1)
    else:
        p.out16(0x1C, 0xF0)      # shades 0: 0 (white), 1: 15 (black)
        p.out8(0x01, 1)          # the background is shade 1
        p.out16(0x22, 0x0000)    # palette 1: shade 0 only
    p.fill(0x1000, 4 << 9, 0x400)        # tile 0 in palette 4, where colour 0 is see-through
    p.store(0x1000, 1 << 9 | 1)          # the corner: tile 1 in palette 1
    p.fill(0x2000, 0, 8), p.fill(0x2010, 0x00FF, 8)   # tile 1: colour 1 all over
    p.out8(0x07, 0x02), p.out8(0x00, 1)
    p.fill(0x0E00, 0xFFFF, 4), p.fill(0x0E08, 0, 4)   # a square wave
    p.out8(0x8F, 0x0E00 >> 6), p.out16(0x80, 0x700), p.out8(0x88, 0xFF), p.out8(0x90, 1), p.out8(0x91, 0x09)
    # the address nobody can see beforehand
    p.store(0x0500, (hidden ^ 0x5555)), p.b(0x81, 0x36, word(0x0500), word(0x5555)), p.store(0x0502, SEGMENT)
    p.store(0x46 * 4, 0x0400), p.store(0x46 * 4 + 2, SEGMENT)
    p.out8(0xC1, 0), p.b(0xB8, word(0x1000), 0x8E, 0xC0)   # ES = the cartridge's memory
    p.b(0x26, 0xFF, 0x06, word(0))
    p.out8(0xB0, 0x40), p.out8(0xB6, 0xFF), p.out8(0xB2, 0x40), p.b(0xFB)
    p.label("loop")
    p.b(0xF4, 0x33, 0xD2)   # hlt; dx = 0
    for select, shift in ((0x40, 8), (0x20, 4), (0x10, 0)):
        p.out8(0xB5, select), p.b(0xE4, 0xB5, 0x25, word(15))
        if shift:
            p.b(0xC1, 0xE0, shift)
        p.b(0x0B, 0xD0)     # or dx, ax
    p.b(0x26, 0x89, 0x16, word(4))
    p.b(0xFF, 0x1E, word(0x0500))   # call far [0500]
    p.b(0x26, 0xA3, word(8))
    p.b(0xB9, word(1000), 0xE2, 0xFE)   # some work: 1000 rounds of LOOP
    p.b(0x2E, 0x80, 0x3E, word(0xF000), 0), p.jump(0x74, "loop")
    p.b(0xFF, 0x06, word(0x0510), 0xA0, word(0x0510), 0x8A, 0xE0)   # ax = the counter's low byte twice
    p.b(0xBF, word(0x10), 0xB9, word((0x8000 - 0x10) // 2), 0xF3, 0xAB), p.jump(0xEB, "loop")
    rom = bytearray(b"\xFF" * 0x40000)
    base = 0x20000
    code = p.done()
    assert len(code) < 0x400
    rom[base:base + len(code)] = code
    handler = bytes([0x50, 0xB0, 0xFF, 0xE6, 0xB6, 0x58, 0xCF])
    rom[base + 0x400:base + 0x400 + len(handler)] = handler
    routine = bytes([0xB8, 0x34, 0x12, 0x05, 0x11, 0x11, 0xCB])   # ax = 1234h + 1111h; ret far
    rom[base + hidden:base + hidden + len(routine)] = routine
    rom[busy] = 0
    rom[-16:] = b"\xEA" + word(0) + word(SEGMENT) + bytes([0, 1, int(colour), 1, 0, 1, save_type, 4 | int(upright), int(second), 0, 0])
    line = "v30mz rom %x %x" % (base + hidden | hidden >> 12 << 24, hidden >> 4 & 255)
    return bytes(rom), busy, line


def main():
    if len(sys.argv) != 3 or sys.argv[1] in ("-h", "--help"):
        sys.exit(__doc__)
    rom, busy, line = cartridge()
    files, found = recompile.library(rom, "library", sys.argv[2])
    assert [Path(f).name for f in files] == ["library_008.c", "library_00F.c", "library_index.c"], files   # (cmake/ws.cmake names them)
    text = ["// Made by tools/ws_test/make_family.py"]
    for name, data in (("family_game", rom), ("family_mono", cartridge(colour=False, save_type=0)[0]),
                       ("family_upright", cartridge(upright=True, save_type=0x10)[0]), ("family_clock", cartridge(second=True)[0])):
        # (256 KB nearly full of FF: only what differs is written down)
        rows = [i for i in range(0, len(data), 16) if data[i:i + 16] != b"\xFF" * 16]
        text.append("static const struct { uint32_t at; uint8_t b[16]; } %s[] = {" % name)
        text += ["    {0x%X, {%s}}," % (i, ",".join(map(str, data[i:i + 16]))) for i in rows] + ["};"]
    text.append("static const uint32_t family_game_busy = 0x%X;" % busy)
    text.append('static const char family_game_hidden[] = "%s";' % line)
    Path(sys.argv[1]).write_text("\n".join(text) + "\n", encoding="utf-8", newline="\n")
    print("WonderSwan family test: " + found)


if __name__ == "__main__":
    main()
