#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes the Virtual Boy part of recomparch_v810_test: the programs of programs.py as cartridges, and their code
recompiled by tools/v810/emit_blocks.py.

    python tools/vb_test/make_programs.py <out.inc> [--roms FOLDER]

--roms also writes the cartridges as .vb files, to try them elsewhere.
"""

import argparse
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "v810"))

import emit_blocks  # noqa: E402
import programs  # noqa: E402


def reader(rom):
    """The program's halfword at an address, as the console's memory map has it; None outside the cartridge."""
    def read_half(addr):
        at = addr & len(rom) - 1
        return int.from_bytes(rom[at:at + 2], "little") if addr >> 24 & 7 == 7 and not addr & 1 else None
    return read_half


def pieces(rom, gap=64):
    """(offset, bytes) of everything that isn't the filler FF."""
    out, at = [], 0
    while at < len(rom):
        if rom[at] == 0xFF:
            at += 1
            continue
        end = at
        while end < len(rom) and rom[end:end + gap] != b"\xFF" * len(rom[end:end + gap]):
            end += 1
        out.append((at, rom[at:end]))
        at = end
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out")
    ap.add_argument("--roms", type=Path)
    a = ap.parse_args()
    out, table, total = ["/* Made by tools/vb_test/make_programs.py */"], [], 0
    for name, (rom, entries) in programs.build().items():
        if a.roms:
            a.roms.mkdir(parents=True, exist_ok=True)
            (a.roms / (name + ".vb")).write_bytes(rom)
        text, code = emit_blocks.emit_code(reader(rom), entries, name)
        out.append(text)
        parts = pieces(rom)
        for at, data in parts:
            out.append("static const uint8_t %s_%X[] = {%s};" % (name, at, ",".join(map(str, data))))
        out.append("static const RomPart %s_parts[] = {%s};" % (name, ", ".join(
            "{0x%X, %d, %s_%X}" % (at, len(data), name, at) for at, data in parts)))
        table.append('    {"%s", 0x%X, %s_parts, %d, %s_blocks, (uint32_t)(sizeof(%s_blocks) / sizeof(V810Block))},' % (
            name, len(rom), name, len(parts), name, name))
        total += len(code.insns)
    out.append("static const VbProgram vb_programs[] = {\n%s\n};" % "\n".join(table))
    Path(a.out).write_text("\n".join(out) + "\n", encoding="utf-8", newline="\n")
    print("Virtual Boy test programs: %d, %d instructions recompiled -> %s" % (len(table), total, a.out))


if __name__ == "__main__":
    main()
