# SPDX-License-Identifier: GPL-3.0-or-later
"""A SNES game's code as the C files of its library (runtime/retro_mesen/snes_library.h), for tools/build_rom_code.py.

    files, found = library(contents, "game", folder, missed_list_or_None)

The main processor's code only: what the sound processor runs is copied into its memory by the game while it plays and is
interpreted. Code that isn't found is interpreted too; the program notes where that happened (missed_code.txt), and the
next build starts looking there as well.
The files are made from the player's own game: they stay on his computer.
"""

import os
import sys
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from snes import cartridge  # noqa: E402
from snes.recompile import OLD, entries, read_missed  # noqa: E402
from w65816 import emit_blocks, flow  # noqa: E402

HEAD = "/* Made by tools/snes/library.py from the player's own game: never publish it. */\n#include \"snes_game.h\"\n\n"
PIECE = 13   # bits: each 8 KB of the processor's memory have a file of their own. (A file full of code takes clang some 170 MB;
             # with 32 KB it would be 600, times the processor's cores)


def read_list(path):
    """The program's list of missed code (runtime/retro/retro_code.h), as recompile.read_missed takes it:
    "w65816 rom <address> <register widths>", both hexadecimal. Lines nobody can read are left out."""
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            lines = f.read().splitlines()
    except OSError:
        return ""
    out = []
    for line in lines:
        w = line.split()
        try:
            if len(w) == 4 and w[:2] == ["w65816", "rom"] and 0 <= int(w[2], 16) < 1 << 24 and 0 <= int(w[3], 16) <= OLD:
                out.append("%d\n" % (int(w[3], 16) << 24 | int(w[2], 16)))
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
    """Writes the files; returns (their paths, what was found, in words). Raises ValueError with a sentence. Several cores can
    compile the pieces, and code found later changes only its own file and the index."""
    cart = cartridge.read(data)
    if cart is None:
        raise ValueError("This doesn't look like a Super Nintendo game.")
    code = flow.find_code(cart.read_byte, entries(cart) + read_missed(read_list(missed) if missed else "", cart))
    os.makedirs(out_dir, exist_ok=True)
    files, declared, rows, texts, piece = [], [], [], [], None

    def write_piece():
        if texts:
            files.append(os.path.join(out_dir, "%s_%03X.c" % (name, piece)))
            write_if_changed(files[-1], HEAD + "\n".join(texts))
            texts.clear()

    for fn, text, table in emit_blocks.functions("f", code, cart.read_byte):   # (in the order of their addresses)
        assert text.startswith("static void ")
        if table[0][2] >> PIECE != piece:
            write_piece()
            piece = table[0][2] >> PIECE
        texts.append("HIDDEN " + text[len("static "):])
        declared.append("HIDDEN void %s(W65816* c);\n" % fn)
        rows += table
    write_piece()
    table = "".join("    {0x%Xu, %s, 0x%Xu, %d, 0x%08Xu},\n" % r for r in sorted(rows)) or "    {0xFFFFFFFFu, 0, 0, 0, 0},\n"
    files.append(os.path.join(out_dir, name + "_index.c"))
    write_if_changed(files[-1], HEAD + "".join(declared) + "\nstatic const W65816Block s_blocks[] = {\n" + table + "};\n"
                     "const SnesCodeBus* snes_bus;\nuint64_t snes_instructions;\n"
                     "const SnesGame* snes_%s(uint32_t abi, const SnesCodeBus* bus)\n{\n"
                     "    static const SnesGame g = { SNES_LIBRARY_ABI, %d, 0x%08Xu, %d, s_blocks, &snes_instructions };\n"
                     "    if (abi != SNES_LIBRARY_ABI)\n        return 0;\n    snes_bus = bus;\n    return &g;\n}\n"
                     % (name, len(data), zlib.crc32(data), max(1, len(rows))))
    return files, "%s cartridge, %d KB: %d instructions in %d functions, %d computed jumps; %d files" % (
        ("LoROM", "HiROM", "ExHiROM")[cart.map] + ("" if cart.chip == "none" else " " + cart.chip), len(cart.rom) // 1024,
        len(code.insns), len(declared), len(code.computed), len(files))
