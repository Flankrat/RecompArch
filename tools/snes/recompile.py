#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Recompiles a SNES game: finds the code of both its processors and writes it out as C++.

    python tools/snes/recompile.py <game.sfc> <out.inc> [--missed FILE] [--sound FILE ...] [--report]

The result holds one function per piece of code and two tables: `game_blocks` (W65816Block) and, for the sound side,
`game_sound_blocks` (Spc700Block). A console's code includes it after runtime/retro_mesen/snes_code.h and gives the tables to
snes_machine_use_code. What wasn't found runs in the interpreter, so a list that is short costs speed and nothing else.

The console writes down where it ran without compiled code (snes_machine_missed, snes_machine_sound_missed), and
the next build starts looking there as well:
  --missed  one place a line, as a decimal number: the register widths and the address (W65816_KEY)
  --sound   a sound program. The game copies it into the sound side's memory, so it is no part of the cartridge that can be
            found: 64 KB, that memory as it was, and behind them the places missed, two bytes each
The output is made from the player's own game file: it stays on his computer.
"""

import argparse
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from cpu8 import blocks  # noqa: E402
from snes import cartridge  # noqa: E402
from spc700 import emit_blocks as spc700  # noqa: E402
from w65816 import emit_blocks as w65816  # noqa: E402

OLD = 7                       # the mode the processor starts in
SOUND_END = 0xFFC0            # behind it the chip's own start-up program can lie over the memory


def entries(cart):
    """Where the console itself enters: the start, and the interrupts, which leave the register widths as they are."""
    def vector(at):
        lo, hi = cart.read_byte(at), cart.read_byte(at + 1)
        return None if lo is None or hi is None else hi << 8 | lo

    found = [OLD << 24 | cart.reset]
    for at, modes in ((0xFFEA, range(4)), (0xFFEE, range(4)), (0xFFFA, (OLD,)), (0xFFFE, (OLD,))):
        to = vector(at)
        if to is not None and cart.read_byte(to) is not None:
            found += [mode << 24 | to for mode in modes]
    return found


def read_missed(text, cart):
    """The places in a console's list; lines that can't be from this cartridge are left out."""
    found = []
    for line in text.split():
        if line.isascii() and line.isdigit() and int(line) >> 24 in (0, 1, 2, 3, OLD) and cart.read_byte(int(line) & 0xFFFFFF) is not None:
            found.append(int(line))
    return found


def sound_file(ram, places):
    return bytes(ram) + b"".join(p.to_bytes(2, "little") for p in places)


def recompile(data, prefix="game", missed="", sounds=()):
    """(C++ text, [flow.Code of the game, of each sound program]). Raises ValueError with a sentence."""
    cart = cartridge.read(data)
    if cart is None:
        raise ValueError("this doesn't look like a Super Nintendo game")
    text, code = w65816.emit_code(cart.read_byte, entries(cart) + read_missed(missed, cart), prefix)
    if not code.insns:        # C++ has no empty tables
        text = "static const W65816Block %s_blocks[] = {{0xFFFFFFFFu, nullptr, 0, 0, 0}};\n" % prefix
    found, rows, seen = [code], [], set()
    for k, sound in enumerate(sounds):
        if len(sound) < 0x10000 or len(sound) % 2:
            raise ValueError("sound program %d isn't one the console wrote" % (k + 1))
        places = [sound[i] | sound[i + 1] << 8 for i in range(0x10000, len(sound), 2)]

        def read_byte(a, ram=sound):
            return None if a & 0xFFF0 == 0xF0 or a >= SOUND_END else ram[a]

        more, new, code = spc700.emit_functions(read_byte, places, "%s_sound%d" % (prefix, k))
        found.append(code)
        for lines, own in zip(more, new):       # the same piece in two programs is one function
            what = own[0][2:], tuple(r[0] for r in own)
            if what not in seen:
                seen.add(what)
                text += lines + "\n"
                rows += own
    if rows:
        text += blocks.table(prefix + "_sound", "Spc700", rows)
    else:
        text += "static const Spc700Block %s_sound_blocks[] = {{0xFFFFFFFFu, nullptr, 0, 0, 0}};\n" % prefix
    return "/* Made by tools/snes/recompile.py from a game file: don't share. */\n" + text, found


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("game", type=Path)
    ap.add_argument("out", type=Path)
    ap.add_argument("--missed", type=Path, help="the console's list of places without compiled code")
    ap.add_argument("--sound", type=Path, nargs="*", default=[], help="sound programs the console wrote")
    ap.add_argument("--report", action="store_true", help="also list the jumps whose targets weren't all found")
    a = ap.parse_args()
    try:
        text, (code, *sound) = recompile(a.game.read_bytes(), "game", a.missed.read_text(encoding="utf-8") if a.missed else "",
                                         [f.read_bytes() for f in a.sound])
    except ValueError as e:
        sys.exit("%s: %s" % (a.game.name, e))
    a.out.write_text(text, encoding="utf-8", newline="\n")
    print("%s: %d instructions recompiled in %d widths, %d computed jumps; %d sound programs, %d instructions" % (
        a.game.name, len(code.insns), len({k >> 24 for k in code.insns}), len(code.computed), len(sound), sum(len(s.insns) for s in sound)))
    if a.report:
        for key in sorted(code.computed):
            print("  computed: %06X in mode %d" % (key & 0xFFFFFF, key >> 24))


if __name__ == "__main__":
    main()
