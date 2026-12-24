#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Recompiles the program of a .nes file: finds its code and writes it out as C++.

    python tools/nes/recompile.py <game.nes> <out.inc> [--missed FILE] [--report]

The result holds one function per piece of code and the table `game_blocks` (M6502Block,
runtime/m6502/m6502_blocks.h); a console includes it after its bus header and m6502_blocks.h.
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

from m6502 import emit_blocks  # noqa: E402
from nes import nes_file  # noqa: E402
from nes.cartridge import Cartridge  # noqa: E402

HEAD = "/* Made by tools/nes/recompile.py from the player's own game: never publish it. */\n#include \"nes_game.h\"\n\n"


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


def read_list(path):
    """The list of missed code the program keeps with a game (runtime/retro/retro_code.h), as read_missed takes it:
    "nes rom <place> <piece>", both hexadecimal; piece: which of the 64 pieces of 1 KB of the processor's memory."""
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            lines = f.read().splitlines()
    except OSError:
        return ""
    out = []
    for line in lines:
        w = line.split()
        try:
            if len(w) == 4 and w[:2] == ["nes", "rom"] and int(w[3], 16) < 64:
                out.append("%d %d\n" % (int(w[2], 16), int(w[3], 16) << 10 | int(w[2], 16) & 0x3FF))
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


def library(data, name, out_dir, missed=None):
    """Writes the C files of a game's library (runtime/retro_mesen/nes_library.h). missed: the program's list, or None.
    Returns (files, what was found, in words). Each 8 KB of the cartridge's program have a file of their own: several cores
    can compile them, and code found later changes only its own file."""
    cart = Cartridge(nes_file.read(data))
    entries = cart.entries() + read_missed(read_list(missed) if missed else "", cart)
    found, code = emit_blocks.emit_functions(cart, entries, "f", bank=cart.bank)
    os.makedirs(out_dir, exist_ok=True)
    files, pieces, declared, rows = [], {}, [], []
    for fn, text, table in found:
        assert text.startswith("static void ")
        declared.append("HIDDEN void %s(M6502* c);\n" % fn)
        rows += table
        pieces.setdefault(table[0][1] >> 13, []).append("HIDDEN " + text[len("static "):])
    for piece, texts in sorted(pieces.items()):
        files.append(os.path.join(out_dir, "%s_%03X.c" % (name, piece)))
        write_if_changed(files[-1], HEAD + "\n".join(texts))
    table = "".join("    {0x%Xu, 0x%Xu, %s, 0x%Xu, %d, 0x%08Xu},\n" % r for r in sorted(rows)) or "    {0, 0xFFFFFFFFu, 0, 0, 0, 0},\n"
    files.append(os.path.join(out_dir, name + "_index.c"))
    write_if_changed(files[-1], HEAD + "".join(declared) + "\nstatic const M6502Block s_blocks[] = {\n" + table + "};\n"
                     "const NesGame* nes_%s(uint32_t abi)\n{\n    static const NesGame g = { NES_LIBRARY_ABI, %d, 0x%08Xu, %d, s_blocks };\n"
                     "    return abi == NES_LIBRARY_ABI ? &g : 0;\n}\n" % (name, len(data), zlib.crc32(data), max(1, len(rows))))
    return files, "board %d, %d KB of program: %d instructions, %d computed jumps, %d jumps into banks not known ahead; %d files" % (
        cart.mapper, len(cart.prg) // 1024, len(code.insns), len(code.computed), len(code.unknown), len(files))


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
