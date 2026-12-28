#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Recompiles the program of a .pce file: finds its code and writes it out as C.

    python tools/pce/recompile.py <game.pce> <out.inc> [--missed FILE] [--report]

The result holds one function per piece of code and the table `game_blocks` (Huc6280Block,
runtime/huc6280/huc6280_blocks.h); include it behind pce_code.h with PCE_CODE defined.
--missed names a list the console wrote while playing: one line per place it ran without compiled
code, "place address" in decimal numbers; this build then starts looking there as well.
tools/build_rom_code.py uses library(): the same code as the C files of a game's library.
The output is made from the player's own game file: it stays on his computer.
"""

import argparse
import os
import sys
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from huc6280 import emit_blocks  # noqa: E402
from pce.card import BANK, BadFile, Card  # noqa: E402

HEAD = "/* Made by tools/pce/recompile.py from the player's own game: never publish it. */\n#include \"pce_game.h\"\n\n"
CD_MARK = b"RecompArch: a PC Engine CD\0"  # runtime/retro_mesen/pce_console.h PceDiscRow
NOTHING = "{0, 0xFFFFFFFFu, 0, 0, 0, 0}"  # C has no empty tables


def read_missed(text, card):
    """The entries of a list of missed places. Lines that can't be from this card are left out."""
    found = []
    for line in text.splitlines():
        parts = line.split()
        if len(parts) != 2 or not all(p.isascii() and p.isdigit() for p in parts):
            continue
        place, addr = map(int, parts)
        if place < len(card.bytes) and addr <= 0xFFFF and place % BANK == addr % BANK:
            found.append((place - addr, addr, {}))
    return found


def recompile(data, missed=""):
    """(C text, flow.Code, Card) of a .pce file's contents. Raises BadFile."""
    card = Card(data)
    text, code = emit_blocks.emit_code(card, card.entries() + read_missed(missed, card), "game")
    if not code.insns:
        text = "static const Huc6280Block game_blocks[] = {%s};\n" % NOTHING
    return "/* Made by tools/pce/recompile.py from a game file: don't share. */\n" + text, code, card


def read_list(path):
    """The list of missed code the program keeps with a game (runtime/retro/retro_code.h), as read_missed takes it:
    "pce rom <place> <window>", both hexadecimal; window: which of the processor's eight."""
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            lines = f.read().splitlines()
    except OSError:
        return ""
    out = []
    for line in lines:
        w = line.split()
        try:
            if len(w) == 4 and w[:2] == ["pce", "rom"] and int(w[3], 16) < 8:
                out.append("%d %d\n" % (int(w[2], 16), int(w[3], 16) << 13 | int(w[2], 16) & 0x1FFF))
        except ValueError:
            continue
    return "".join(out)


def write_if_changed(path, text):
    try:
        with open(path, encoding="utf-8") as f:
            if f.read() == text:
                return
    except OSError:
        pass
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)


def write_index(data, name, out_dir, declared, table, count):
    """The file with the table of a library's functions, and what the program asks it for. Returns its path."""
    path = os.path.join(out_dir, name + "_index.c")
    write_if_changed(path, HEAD + "".join(declared) + "\nstatic const Huc6280Block s_blocks[] = {\n" + table + "};\n"
                     "const PceGame* pce_%s(uint32_t abi)\n{\n    static const PceGame g = { PCE_LIBRARY_ABI, %d, 0x%08Xu, %d, s_blocks };\n"
                     "    return abi == PCE_LIBRARY_ABI ? &g : 0;\n}\n" % (name, len(data), zlib.crc32(data), count))
    return path


def library_without_code(data, name, out_dir):
    """A CD game's: its code is loaded into memory while it runs, where the console always interprets it."""
    os.makedirs(out_dir, exist_ok=True)
    return [write_index(data, name, out_dir, [], "    " + NOTHING + ",\n", 1)], "a CD game: its code runs from memory, so there is nothing to compile ahead"


def library(data, name, out_dir, missed=None):
    """Writes the C files of a game's library (runtime/retro_mesen/pce_library.h). missed: the program's list, or None.
    Returns (files, what was found, in words). Each bank of the card has a file of its own: several cores
    can compile them, and code found later changes only its own file."""
    if data.startswith(CD_MARK):
        return library_without_code(data, name, out_dir)
    card = Card(data)
    entries = card.entries() + read_missed(read_list(missed) if missed else "", card)
    found, code = emit_blocks.emit_functions(card, entries, "f")
    os.makedirs(out_dir, exist_ok=True)
    files, pieces, declared, rows = [], {}, [], []
    for fn, text, table in found:
        assert text.startswith("static void ")
        declared.append("HIDDEN void %s(Huc6280* c);\n" % fn)
        rows += table
        pieces.setdefault(table[0][1] // BANK, []).append("HIDDEN " + text[len("static "):])
    for piece, texts in sorted(pieces.items()):
        files.append(os.path.join(out_dir, "%s_%03X.c" % (name, piece)))
        write_if_changed(files[-1], HEAD + "\n".join(texts))
    table = "".join("    {0x%Xu, 0x%Xu, %s, 0x%Xu, %d, 0x%08Xu},\n" % r for r in sorted(rows)) or "    " + NOTHING + ",\n"
    files.append(write_index(data, name, out_dir, declared, table, max(1, len(rows))))
    return files, "%d KB of program: %d instructions, %d computed jumps, %d jumps into banks not known ahead; %d files" % (
        card.used // 1024, len(code.insns), len(code.computed), len(code.unknown), len(files))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("game", type=Path)
    ap.add_argument("out", type=Path)
    ap.add_argument("--missed", type=Path, help="the console's list of places without compiled code")
    ap.add_argument("--report", action="store_true", help="also list the jumps whose targets weren't found")
    a = ap.parse_args()
    try:
        text, code, card = recompile(a.game.read_bytes(), a.missed.read_text(encoding="utf-8") if a.missed else "")
    except BadFile as e:
        sys.exit("%s: %s" % (a.game.name, e))
    a.out.write_text(text, encoding="utf-8", newline="\n")
    size = sum(n for _, n in code.insns.values())
    print("%s: %d KB of program; %d instructions (%d bytes) recompiled, %d computed jumps and %d jumps into unknown banks left to the "
          "interpreter" % (a.game.name, card.used // 1024, len(code.insns), size, len(code.computed), len(code.unknown)))
    if a.report:
        for name, places in (("computed", code.computed), ("unknown bank", sorted(code.unknown))):
            for shift, addr in places:
                print("  %s: address %04X, place %X" % (name, addr, addr + shift))


if __name__ == "__main__":
    main()
