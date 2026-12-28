#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes the game of recomparch_vb_family_test, a program of our own, and the C files of its library.

    python tools/vb_test/make_family.py <out.inc> <folder for the library's C files> [--rom FILE]

The game counts its starts in the cartridge's memory at 0, keeps the 16 buttons at 4 and fills the left eye's picture, the right
eye's only half; the light is stronger while A is held and, while R is held, follows how often it asked before the picture came (so
that a clock too many in compiled code is seen). It plays a tone, louder on the left. One routine is only reached through an address in work memory,
which the finder can't know: the first library misses it.
family_game_busy: the byte whose lowest bit makes the game change its save in every picture, 16 bytes before the memory's end.
--rom also writes the cartridge as a .vb file.
"""

import argparse
import math
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
sys.path.insert(0, str(Path(__file__).resolve().parent))

import programs as own  # noqa: E402
from vb import recompile  # noqa: E402


def family_game():
    p = own.Program("RA TEST FAMILY")
    a = p.a
    p.shorts("tiles", [0] * 8 + [0xFFFF] * 8)
    p.shorts("columns", own._columns())
    p.shorts("map", [1] * 4096)
    p.shorts("worlds", own._world(0x0040, 0, 0, 0, 0, 0, 0, 0, 0) * 30                 # END
             + own._world(0x4000, 0, 0, 0, 0, 0, 0, 191, 223) + own._world(0x8000, 0, 0, 0, 0, 0, 0, 383, 223))
    p.shorts("wave", [int(31.5 + 31 * math.sin(2 * math.pi * i / 32)) for i in range(32)])
    a.li(24, 0x06000000)
    a.op("LD.W", 24, 10, 0)
    a.op("ADD", 0, 10, 1)
    a.op("ST.W", 24, 10, 0)
    p.copy("tiles", own.CHARS, 16)
    p.copy("columns", own.COLUMNS, 512)
    p.copy("map", own.MAP, 4096)
    p.copy("worlds", own.WORLDS, 32 * 16)
    # the tone: a wave, then the first channel's registers
    a.li(12, "wave")
    a.li(13, 0x01000000)
    a.op("MOVEA", 0, 14, 32)
    a.label("waves")
    a.op("LD.H", 12, 15, 0)
    a.op("ST.B", 13, 15, 0)
    a.op("ADD", 0, 12, 2)
    a.op("ADD", 0, 13, 4)
    a.op("ADD", 0, 14, -1)
    a.op("BNZ", to="waves")
    a.li(13, 0x01000400)
    for reg, value in ((0x04, 0xF6), (0x08, 0x00), (0x0C, 0x06), (0x10, 0xF0), (0x14, 0), (0x18, 0), (0x00, 0x80)):
        a.op("MOVEA", 0, 10, value)
        a.op("ST.B", 13, 10, reg)
    p.display(0)
    a.li(22, 0x05000000)
    a.op("MOV", 0, 25, 0)
    a.li(26, 0x0600FFF0)
    a.li(15, "hidden")
    a.op("ST.W", 22, 15, 8)
    a.label("frame")
    a.op("MOV", 0, 9, 0)
    a.label("asking")                                     # wait: has a new picture begun?
    a.op("ADD", 0, 9, 1)
    a.op("LD.H", 20, 10, 0)
    a.op("ANDI", 10, 10, 8)
    a.op("BZ", to="asking")
    a.op("ST.H", 20, 10, 4)
    a.op("MOVEA", 0, 10, 0x84)
    a.op("ST.B", 21, 10, 0x28)
    a.label("reading")                                    # the pad, bit by bit
    a.op("LD.B", 21, 10, 0x28)
    a.op("ANDI", 10, 10, 2)
    a.op("BNZ", to="reading")
    a.op("IN.B", 21, 10, 0x14)
    a.op("SHL", 0, 10, 8)
    a.op("IN.B", 21, 11, 0x10)
    a.op("OR", 11, 10)
    a.op("ST.H", 24, 10, 4)
    busy = 2 * len(a.halves)
    a.op("ADD", 0, 25, 0)
    a.op("ST.W", 26, 25, 0)
    a.li(own.RA, "back")
    a.op("LD.W", 22, 14, 8)
    a.op("JMP", 14)
    a.label("hidden")                                     # behind a jump, not behind another routine's end
    a.op("ANDI", 10, 11, 0x10)
    a.op("BZ", to="plain")
    a.op("ANDI", 9, 11, 31)
    a.op("BT", to="add")
    a.label("plain")
    a.op("ANDI", 10, 11, 4)
    a.op("SHL", 0, 11, 3)
    a.label("add")
    a.op("ADDI", 11, 11, 32)
    a.ret()
    a.label("back")
    a.op("ST.H", 20, 11, 0x24)
    a.op("JR", to="frame")
    hidden = a.labels["hidden"]
    return p.finish()[0], busy, hidden


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out", type=Path)
    ap.add_argument("folder")
    ap.add_argument("--rom", type=Path)
    a = ap.parse_args()
    rom, busy, hidden = family_game()
    if a.rom:
        a.rom.write_bytes(rom)
    a.out.write_text("/* Made by tools/vb_test/make_family.py */\nstatic const unsigned char family_game[] = {\n%s\n};\n"
                     "static const int family_game_busy = %d;\nstatic const char family_game_hidden[] = \"v810 rom %x 0\\n\";\n" % (
                         ",\n".join(",".join(map(str, rom[i:i + 64])) for i in range(0, len(rom), 64)), busy, hidden),
                     encoding="utf-8", newline="\n")
    files, found = recompile.library(rom, "library", a.folder)
    assert [Path(f).name for f in files] == ["library_01C00.c", "library_3FFFF.c", "library_index.c"], files   # (cmake/vb.cmake names them)
    print("Virtual Boy family test: " + found)


if __name__ == "__main__":
    main()
