#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Recompiles the program of a .nes file: finds its code and writes it out as C++.

    python tools/nes/recompile.py <game.nes> <out.inc> [--missed FILE] [--report]

The result holds one function per piece of code and the table `game_blocks` (M6502Block,
runtime/m6502/m6502_blocks.h); a console includes it after its bus header and m6502_blocks.h.
--missed names a list the console wrote while playing: one line per place it ran without compiled
code, "place address" in decimal numbers; this build then starts looking there as well.
The output is made from the player's own game file: it stays on his computer.
"""

import argparse
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from m6502 import emit_blocks  # noqa: E402
from nes import nes_file  # noqa: E402
from nes.cartridge import Cartridge  # noqa: E402


def read_missed(text, cart):
    """The (shift, address) pairs of a list of missed places. Lines that can't be from this cartridge are left out."""
    found = []
    for line in text.splitlines():
        parts = line.split()
        if len(parts) != 2 or not all(p.isascii() and p.isdigit() for p in parts):
            continue
        place, addr = map(int, parts)
        window = cart.window(addr)
        if window is None or place >= len(cart.prg):
            continue
        shift = place - addr
        if (window[0] + shift) % min(window[1], len(cart.prg)) == 0:  # a bank of this board begins there
            found.append((shift, addr))
    return found


def recompile(data, missed=""):
    """(C++ text, flow.Code, Cartridge) of a .nes file's contents. Raises nes_file.BadFile."""
    cart = Cartridge(nes_file.read(data))
    text, code = emit_blocks.emit_code(cart, cart.entries() + read_missed(missed, cart), "game", bank=cart.bank)
    if not code.insns:  # C++ has no empty tables
        text = "static const M6502Block game_blocks[] = {{0, 0xFFFFFFFFu, nullptr, 0, 0, 0}};\n"
    return "/* Made by tools/nes/recompile.py from a game file: don't share. */\n" + text, code, cart


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("game", type=Path)
    ap.add_argument("out", type=Path)
    ap.add_argument("--missed", type=Path, help="the console's list of places without compiled code")
    ap.add_argument("--report", action="store_true", help="also list the jumps whose targets weren't found")
    a = ap.parse_args()
    try:
        text, code, cart = recompile(a.game.read_bytes(), a.missed.read_text(encoding="utf-8") if a.missed else "")
    except nes_file.BadFile as e:
        sys.exit("%s: %s" % (a.game.name, e))
    a.out.write_text(text, encoding="utf-8", newline="\n")
    size = sum(n for _, n in code.insns.values())
    print("%s: board %d, %d KB of program; %d instructions (%d bytes) recompiled, %d computed jumps and %d jumps into unknown banks left to the "
          "interpreter" % (a.game.name, cart.mapper, len(cart.prg) // 1024, len(code.insns), size, len(code.computed), len(code.unknown)))
    if a.report:
        for name, places in (("computed", code.computed), ("unknown bank", sorted(code.unknown))):
            for shift, addr in places:
                print("  %s: address %04X, place %X" % (name, addr, addr + shift))


if __name__ == "__main__":
    main()
