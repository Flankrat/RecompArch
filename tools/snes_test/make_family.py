#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes the games of recomparch_snes_family_test, our own programs, and the C files of one's library.

    python tools/snes_test/make_family.py <out.inc> <folder for the library's C files>

  family_game   counts its starts at 70:0000, keeps what both pads hold at 70:0001 to 0004, shows the first one's buttons as
                the picture's colour (with R held: how many turns it waited for the picture's end), and plays a tone.
                family_game_busy: where its NOP lies that a test turns into INC A, so that the save changes in every
                picture
  lost_game     its sound program jumps to where nothing is
  chip_game     a Super FX cartridge whose chip leaves a sum in its RAM, which is the save
The library: family_game's code as tools/snes/library.py writes it, in library_004.c, library_007.c and library_index.c.
"""

import argparse
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import make_machine as machine  # noqa: E402  (it puts tools/ on the path)
from snes import library  # noqa: E402


def family_game():
    r = machine.begin()
    r.put(0xAF, 0x00, 0x00, 0x70, 0x1A, 0x8F, 0x00, 0x00, 0x70)         # LDA 70:0000, INC A, STA 70:0000
    r.put(0xAD, 0x00, 0x1E, 0x1A, 0x8D, 0x00, 0x1E, 0x8F, 0x06, 0x00, 0x70)    # LDA 1E00, INC A, STA 1E00, STA 70:0006: counts resets
    r.put(0xAF, 0x00, 0x1E, 0x7F, 0x1A, 0x8F, 0x00, 0x1E, 0x7F, 0x8F, 0x07, 0x00, 0x70)    # the same in the memory's other half: 7F:1E00, 70:0007
    machine.upload(r, "send", 0xA000, machine.tone())
    r.put("=blank", 0xAD, 0x12, 0x42, 0x30, "~blank")                   # LDA 4212, BMI: not between two pictures
    r.set(0x2100, 0x0F), r.set(0x212C, 0), r.set(0x4200, 0x81)          # picture on, nothing but its colour; interrupt, pads
    # wait in a loop, not with WAI, for end()'s interrupt to count: so it comes in the middle of this code, and how many turns
    # that took tells whether compiled code gives way at the same cycle. Behind it the pads are read
    r.put("=loop", 0x64, 0x18, 0xA5, 0x10, "=turn", 0xE6, 0x18, 0xC5, 0x10, 0xF0, "~turn")   # STZ 18, LDA 10, INC 18, CMP 10, BEQ
    for k in range(4):
        r.put(0xAD, 0x18 + k, 0x42, 0x8F, 1 + k, 0x00, 0x70)            # LDA 4218 + k, STA 70:0001 + k
    r.put(0x9C, 0x21, 0x21, 0xA5, 0x12, 0x8D, 0x22, 0x21)               # STZ 2121, LDA 12, STA 2122
    r.put(0x29, 0x10, 0xF0, "~plain", 0xA5, 0x18, 0x80, "~show")        # AND #10, BEQ plain, LDA 18, BRA show
    r.put("=plain", 0xA5, 0x13, "=show", 0x8D, 0x22, 0x21)              # LDA 13, STA 2122
    r.put(0xAF, 0x05, 0x00, 0x70)                                       # LDA 70:0005
    busy = r.at - 0x8000
    r.put(0xEA, 0x8F, 0x05, 0x00, 0x70)                                 # NOP (or INC A), STA 70:0005
    r.put(0xA5, 0x10, 0x8D, 0x40, 0x21, 0x80, "~loop")                  # LDA 10, STA 2140, BRA loop
    return machine.end(r, "RECOMPARCH FAMILY"), busy


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out", type=Path)
    ap.add_argument("folder", type=Path)
    a = ap.parse_args()
    game, busy = family_game()
    text = [machine.numbers("family_game", game), "static const int family_game_busy = %d;\n" % busy,
            machine.numbers("lost_game", machine.picture([bytes([0x5F, 0xC5, 0xFF])])), machine.numbers("chip_game", machine.superfx()), machine.numbers("held_game", machine.fxrom(keep=True))]
    a.out.write_text("\n".join(text), encoding="utf-8", newline="\n")
    files, found = library.library(game, "library", str(a.folder))
    assert [Path(f).name for f in files] == ["library_004.c", "library_007.c", "library_index.c"], files   # (cmake/snes_family.cmake names them)
    # two more libraries, in folders of their own: the same game in a file with a copier's 512 bytes in front, and the program that
    # runs on where a Super FX has taken the cartridge
    for folder, data, pieces in (("copied", bytes(512) + game, 2), ("held", machine.fxrom(keep=True), 3)):
        (a.folder / folder).mkdir(exist_ok=True)
        more, _ = library.library(data, "library", str(a.folder / folder))
        assert len(more) == pieces + 1, more
    print("SNES family test: " + found)


if __name__ == "__main__":
    main()
