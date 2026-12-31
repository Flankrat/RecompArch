# SPDX-License-Identifier: GPL-3.0-or-later
"""Translates a PlayStation 2 program (an ELF for the main processor) into C++.

Reads the file; the shared MIPS front end (tools/mips) finds the code and writes it, with the
R5900's own table and meanings (tools/mips/r5900.py, runtime/ps2/ee_ops.h). What isn't found is not
lost: the running program leaves for the interpreter there and comes back at the next known place.

The files hold the program itself, translated: they are for the player who owns it, not to publish.

Usage:
  python tools/ps2/ee_translate.py GAME.ELF out_folder [--report]
"""
import argparse
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from mips import emit, flow  # noqa: E402
from mips.r5900 import R5900  # noqa: E402

RAM = 32 << 20
SCRATCHPAD = 16 << 10


class ElfError(Exception):
    pass


def read_program(data):
    """(entry, [(address, bytes)]) of an ELF for the main processor. C++ twin: ps2::ReadProgram."""
    if len(data) < 52 or data[:7] != b"\x7fELF\x01\x01\x01":
        raise ElfError("not a 32-bit little-endian ELF file")
    kind, machine, _, entry, phoff = struct.unpack_from("<HHIII", data, 16)
    phsize, phnum = struct.unpack_from("<HH", data, 42)
    if machine != 8 or kind != 2:
        raise ElfError("not a program for the PlayStation 2's main processor")
    if phsize != 32 or phoff + phnum * 32 > len(data):
        raise ElfError("the program table is cut off")
    parts, together = [], 0
    for n in range(phnum):
        ptype, off, va, _, fsz, msz = struct.unpack_from("<6I", data, phoff + n * 32)
        if ptype != 1 or fsz == 0:
            continue
        if off + fsz > len(data) or fsz > msz:
            raise ElfError("a part of the program lies past the end of the file")
        scratchpad = va >> 28 == 7  # else RAM, seen at 0, 0x2..., 0x3... (uncached), 0x8... or 0xA... (the kernel's view)
        where, room = va & (0x0FFFFFFF if va >> 28 in (3, 7) else 0x1FFFFFFF), SCRATCHPAD if scratchpad else RAM
        if where + msz > room:
            raise ElfError(f"part {n} of the program doesn't fit the console's memory")
        together += fsz  # many parts may name the same place in the file
        if together > RAM + SCRATCHPAD:
            raise ElfError("the parts of the program together are bigger than the console's memory")
        parts.append((va, data[off:off + fsz]))
    if entry & 3 or not any(va <= entry < va + len(blob) for va, blob in parts):
        raise ElfError("the program's start address lies outside it" if parts else "the program is empty")
    return entry, parts


def find(data):
    """The code of a program file's bytes, as a flow.Program."""
    entry, parts = read_program(data)
    pieces = [flow.Piece(va + (-va & 3), blob[-va & 3:]) for va, blob in parts]
    return flow.Program(R5900, pieces, [entry]).find()


def translate(data, name="main"):
    """({file name: C++ text}, facts) of a program file's bytes."""
    prog = find(data)
    blocks = [b for f in prog.functions for b in f.blocks.values()]
    if not blocks or not any(prog.insn(e) for e in prog.entries): # (a jump as the last word is no block: its slot is missing)
        raise ElfError("there is no code at the program's start address")
    return emit.write(prog, name, bus="ps2/ee_mips.h", suffix=".cpp"), {
        "functions": len(prog.functions), "blocks": len(blocks), "instructions": sum(b.end - b.start for b in blocks) // 4}


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("elf")
    ap.add_argument("out")
    ap.add_argument("--report", action="store_true", help="say how much was found")
    a = ap.parse_args()
    with open(a.elf, "rb") as f:
        data = f.read()
    try:
        files, facts = translate(data)
    except ElfError as e:
        print(f"{a.elf}: {e}", file=sys.stderr)
        return 1
    os.makedirs(a.out, exist_ok=True)
    for name, text in files.items():
        with open(os.path.join(a.out, name), "w", encoding="utf-8", newline="\n") as f:
            f.write(text)
    if a.report:
        print(", ".join(f"{v} {k}" for k, v in facts.items()))
    return 0


if __name__ == "__main__":
    sys.exit(main())
