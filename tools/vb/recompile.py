#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""A Virtual Boy game's code as the C files of its library (runtime/retro_vb/vb_library.h), for tools/build_rom_code.py.

    files, found = library(contents, "game", folder, missed_list_or_None)
    python tools/vb/recompile.py <game.vb> <folder> [missed_code.txt]      writes them, to look at

Code that isn't found (reached through an address the game keeps in its memory) is interpreted; the program notes where that
happened (missed_code.txt), and the next build starts looking there as well.
The files are made from the player's own game: they stay on his computer.
"""

import argparse
import os
import sys
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from v810 import emit_blocks, flow, isa  # noqa: E402

HEAD = "/* Made by tools/vb/recompile.py from the player's own game: never publish it. */\n#include \"retro_vb/vb_game.h\"\n\n"
PIECE = 14   # bits: each 16 KB of the cartridge have a file of their own
START = 0xFFFFFFF0
RETURN = 0x181F         # JMP [r31]
MOST_LOOKED_AT = 2000   # instructions, before a function without an end is no function
# where the processor goes for interrupts (pad, timer, cartridge, link, picture chip) and for its own faults
VECTORS = (0xFFFFFE00, 0xFFFFFE10, 0xFFFFFE20, 0xFFFFFE30, 0xFFFFFE40,
           0xFFFFFF60, 0xFFFFFF80, 0xFFFFFF90, 0xFFFFFFA0, 0xFFFFFFB0, 0xFFFFFFC0, 0xFFFFFFD0)


def is_cartridge(rom):
    """As runtime/retro_vb/vb_cartridge.h: a power of two in size, with a jump in the 16 bytes the processor starts at."""
    size = len(rom)
    if not 1024 <= size <= 1 << 24 or size & size - 1:
        return False
    at = size - 16
    while at < size:
        half = rom[at] | rom[at + 1] << 8
        insn = isa.decode(half)
        if insn.name in ("Bcond", "JMP", "JR", "JAL") and insn.cond != 13:
            return at + insn.size <= size
        if insn.name in ("TRAP", "RETI", "HALT") or half >> 10 in (0x1B, 0x32, 0x36):
            return False
        at += insn.size
    return False


def reader(rom):
    """The program's halfword at an address, as the console's memory map has it; None outside the cartridge."""
    def read_half(addr):
        at = addr & len(rom) - 1
        return rom[at] | rom[at + 1] << 8 if addr >> 24 & 7 == 7 and not addr & 1 else None
    return read_half


def read_list(path):
    """The addresses in the program's list of missed code (runtime/retro/retro_code.h): lines "v810 rom <address> 0", hexadecimal.
    Lines nobody can read are left out."""
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            lines = f.read().splitlines()
    except OSError:
        return []
    out = set()
    for line in lines:
        w = line.split()
        try:
            if len(w) == 4 and w[:2] == ["v810", "rom"] and 0 <= int(w[2], 16) < 1 << 32:
                out.add(int(w[2], 16))
        except ValueError:
            continue
    return sorted(out)


def pointers(rom):
    """Every word of the cartridge that could be the address of something in it"""
    size, out = len(rom), set()
    for at in range(3, size, 4):
        if rom[at] == 7 and not rom[at - 3] & 1:   # (0x07......, even: where compilers put the cartridge)
            out.add(int.from_bytes(rom[at - 3:at + 1], "little"))
    return {a for a in out if a & 0xFFFFFF < size}


def is_function(read_half, addr):
    """Does a function begin here? It does if the one before ends right in front of it (with a jump back, perhaps two bytes to fill
    up the word) and the instructions from here on make sense until they come to such a jump themselves."""
    before = read_half(addr - 2)
    if before in (0, 0x9A00):   # (filled up: MOV r0, r0 or a branch that never does)
        before = read_half(addr - 4)
    if before != RETURN:
        return False
    for _ in range(MOST_LOOKED_AT):
        half = read_half(addr)
        if half is None:
            return False
        insn = isa.decode(half, read_half(addr + 2) or 0)
        if insn.name in ("ILLEGAL", "TRAP", "HALT") or half == 0:
            return False
        if insn.name in ("JMP", "JR") or insn.cond == 5:
            return True
        addr += insn.size
    return False


def find_all(rom, missed):
    """All code that can be found: from where the processor starts, and from every address of a function that the code puts
    together or that stands in the cartridge (methods of objects are only called through such addresses)."""
    read_half = reader(rom)
    # (the finder begins with the last one, and what it knows of the registers counts where it comes first: so the start)
    entries, looked_at, more = [*missed, *VECTORS, START], set(), pointers(rom)
    while True:
        code = flow.find_code(read_half, entries)
        more = (more | code.constants) - looked_at
        looked_at |= more
        found = [a for a in sorted(more) if a not in code.leaders and is_function(read_half, a)]
        if not found:
            return code
        entries = found + entries
        more = set()


def write_if_changed(path, text):
    try:
        with open(path, encoding="utf-8") as f:
            if f.read() == text:
                return
    except OSError:
        pass
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)


def library(rom, name, out_dir, missed=None):
    """Writes the files; returns (their paths, what was found, in words). Raises ValueError with a sentence. Several cores can
    compile the pieces, and code found later changes only its own file and the index."""
    if not is_cartridge(rom):
        raise ValueError("This doesn't look like a Virtual Boy game.")
    code = find_all(rom, read_list(missed) if missed else [])
    os.makedirs(out_dir, exist_ok=True)
    files, declared, rows, texts, piece, count = [], [], [], [], None, 0

    def write_piece():
        if texts:
            files.append(os.path.join(out_dir, "%s_%05X.c" % (name, piece)))
            write_if_changed(files[-1], HEAD + "\n".join(texts))
            texts.clear()

    for fn, text, table in emit_blocks.functions("f", code):   # (in the order of their addresses)
        assert text.startswith("static void ")
        if table[0][2] >> PIECE != piece:
            write_piece()
            piece = table[0][2] >> PIECE
        texts.append("HIDDEN " + text[len("static "):])
        declared.append("HIDDEN void %s(V810* c);\n" % fn)
        rows += table
        count += 1
    write_piece()
    rows.sort()
    files.append(os.path.join(out_dir, name + "_index.c"))
    write_if_changed(files[-1], HEAD + "".join(declared) + "\nstatic const V810Block s_blocks[] = {\n"
                     + "".join("    {0x%Xu, %s, 0x%Xu, %d, 0x%08Xu},\n" % r for r in rows) + "};\n"
                     "const VbGame* vb_%s(uint32_t abi)\n{\n"
                     "    static const VbGame g = { VB_LIBRARY_ABI, %d, 0x%08Xu, %d, s_blocks };\n"
                     "    return abi == VB_LIBRARY_ABI ? &g : 0;\n}\n" % (name, len(rom), zlib.crc32(rom), len(rows)))
    return files, "%d KB: %d instructions in %d functions, %d computed jumps; %d files" % (
        len(rom) // 1024, len(code.insns), count, len(code.computed), len(files))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("rom")
    ap.add_argument("folder")
    ap.add_argument("missed", nargs="?")
    a = ap.parse_args()
    try:
        print(library(Path(a.rom).read_bytes(), "game", a.folder, a.missed)[1])
    except ValueError as e:
        sys.exit(str(e))


if __name__ == "__main__":
    main()
