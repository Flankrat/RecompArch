#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Recompiles the program of a Master System, Game Gear or SG-1000 game file: finds its code and writes it out as C.

    python tools/sms/recompile.py <game.sms> <out.inc> [--missed FILE] [--report]

The result holds one function per piece of code and the table `game_blocks` (SmsBlock, runtime/retro_mesen/sms_library.h); include
it behind sms_code.h and sms_library.h with SMS_CODE defined.
--missed names a list the console wrote while playing: one line per place it ran without compiled code, "place address" in decimal
numbers; this build then starts looking there as well.
tools/build_rom_code.py uses library(): the same code as the C files of a game's library.
The output is made from the player's own game file: it stays on his computer.
"""

import argparse
import os
import sys
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from cpu8 import blocks  # noqa: E402
from sms.cart import BadFile, Cart  # noqa: E402
from sms.flow import find_code  # noqa: E402
from z80 import emit_blocks  # noqa: E402

HEAD = "/* Made by tools/sms/recompile.py from the player's own game: never publish it. */\n#include \"sms_game.h\"\n\n"
NOTHING = "{0, 0xFFFFFFFFu, 0, 0, 0, 0}"  # C has no empty tables
PIECE = 0x4000


class _Part:
    """The code at one shift, as z80/emit_blocks.py and cpu8/blocks.py want it: address -> instruction."""

    def __init__(self):
        self.insns, self.leaders = {}, set()


def read_missed(text, cart):
    """The entries of a list of missed places. Lines that can't be from this cartridge are left out."""
    found = []
    for line in text.splitlines():
        parts = line.split()
        if len(parts) != 2 or not all(p.isascii() and p.isdigit() for p in parts):
            continue
        place, addr = map(int, parts)
        k = cart.window(addr)
        if k is None or place >= len(cart.bytes):
            continue
        w = cart.windows[k]
        shown = tuple(place // (w.end - w.first) if j == k else v.bank if v.fixed >= 0 or v.first < 0x8000 else None for j, v in enumerate(cart.windows))
        if cart.place(shown, addr) == place:
            found.append((addr, shown))
    return found


def functions(cart, entries, prefix, max_insns=400):
    """All code reachable from `entries`: ([(name, C text, its rows of the table)], flow.Code)."""
    code, parts, found = find_code(cart, entries), {}, []
    for (shift, addr), v in code.insns.items():
        parts.setdefault(shift, _Part()).insns[addr] = v
    for shift, addr in code.leaders:
        if shift in parts:
            parts[shift].leaders.add(addr)
    for shift, part in sorted(parts.items()):
        def read_byte(a, shift=shift):
            return cart.bytes[(a & 0xFFFF) + shift]
        found += blocks.functions("%s_%X" % (prefix, shift & 0xFFFFFFFF), "Z80", part.insns, part.leaders, read_byte,
                                  emit_blocks._lines_of(read_byte, part), max_insns, cart.window, shift)
    return found, code


def row(r):
    addr, place, fn, first, size, crc = r
    return "    {0x%Xu, 0x%Xu, %s, 0x%Xu, %d, 0x%08Xu},\n" % (addr, place, fn, first, size, crc)


def recompile(data, missed="", prefix="game"):
    """(C text, flow.Code, Cart) of a game file's contents. Raises BadFile."""
    cart = Cart(data)
    found, code = functions(cart, cart.entries() + read_missed(missed, cart), prefix)
    rows = sorted(r for _, _, t in found for r in t)
    table = "static const SmsBlock %s_blocks[] = {\n%s};\n" % (prefix, "".join(map(row, rows)) or "    " + NOTHING + ",\n")
    return "/* Made by tools/sms/recompile.py from a game file: don't share. */\n" + "\n".join([t for _, t, _ in found] + [""]) + table, code, cart


def read_list(path):
    """The list of missed code the program keeps with a game (runtime/retro/retro_code.h), as read_missed takes it:
    "sms rom <place> <address / 2000h>", both hexadecimal."""
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            lines = f.read().splitlines()
    except OSError:
        return ""
    out = []
    for line in lines:
        w = line.split()
        try:
            if len(w) == 4 and w[:2] == ["sms", "rom"] and int(w[3], 16) < 8:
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


def library(data, name, out_dir, missed=None):
    """Writes the C files of a game's library (runtime/retro_mesen/sms_library.h). missed: the program's list, or None.
    Returns (files, what was found, in words). Every 16 KB of the file have a C file of their own: several cores can compile them,
    and code found later changes only its own."""
    cart = Cart(data)
    found, code = functions(cart, cart.entries() + read_missed(read_list(missed) if missed else "", cart), "f")
    os.makedirs(out_dir, exist_ok=True)
    files, pieces, declared, rows = [], {}, [], []
    for fn, text, table in found:
        assert text.startswith("static void ")
        declared.append("HIDDEN void %s(Z80* c);\n" % fn)
        rows += table
        pieces.setdefault(table[0][1] // PIECE, []).append("HIDDEN " + text[len("static "):])
    for piece, texts in sorted(pieces.items()):
        files.append(os.path.join(out_dir, "%s_%03X.c" % (name, piece)))
        write_if_changed(files[-1], HEAD + "\n".join(texts))
    files.append(os.path.join(out_dir, name + "_index.c"))
    write_if_changed(files[-1], HEAD + "".join(declared) + "\nstatic const SmsBlock s_blocks[] = {\n" + ("".join(map(row, sorted(rows))) or "    " + NOTHING + ",\n") + "};\n"
                     "const SmsGame* sms_%s(uint32_t abi)\n{\n    static const SmsGame g = { SMS_LIBRARY_ABI, %d, 0x%08Xu, %d, s_blocks };\n"
                     "    return abi == SMS_LIBRARY_ABI ? &g : 0;\n}\n" % (name, len(data), zlib.crc32(data), max(1, len(rows))))
    return files, "%d KB of program: %d instructions, %d computed jumps, %d jumps into banks not known ahead; %d files" % (
        cart.used // 1024, len(code.insns), len(code.computed), len(code.unknown), len(files))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("game", type=Path)
    ap.add_argument("out", type=Path)
    ap.add_argument("--missed", type=Path, help="the console's list of places without compiled code")
    ap.add_argument("--report", action="store_true", help="also list the jumps whose targets weren't found")
    a = ap.parse_args()
    try:
        text, code, cart = recompile(a.game.read_bytes(), a.missed.read_text(encoding="utf-8") if a.missed else "")
    except BadFile as e:
        sys.exit("%s: %s" % (a.game.name, e))
    a.out.write_text(text, encoding="utf-8", newline="\n")
    print("%s: %d KB of program (%s); %d instructions recompiled, %d computed jumps and %d jumps into unknown banks left to the interpreter" % (
        a.game.name, cart.used // 1024, cart.board, len(code.insns), len(code.computed), len(code.unknown)))
    if a.report:
        for name, places in (("computed", code.computed), ("unknown bank", sorted(code.unknown))):
            for shift, addr in places:
                print("  %s: address %04X, place %X" % (name, addr, addr + shift))


if __name__ == "__main__":
    main()
