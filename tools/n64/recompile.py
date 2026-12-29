#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Recompiles the program of a Nintendo 64 cartridge file: finds its code and writes it out as C.

    python tools/n64/recompile.py <game.z64> <folder> [--missed FILE] [--report]
    python tools/n64/recompile.py --interpreter <file.c>      the interpreter, for the program itself (cmake/n64.cmake)

The finding is tools/mips/n64_code.py's and n64_finder.py's, the writing n64_emit.py's. What isn't found, or isn't in memory as it
was when it was compiled, is interpreted. --missed names the list the console keeps of code it had to interpret
(missed_code.txt, runtime/retro/retro_code.h); this build then looks there as well.
The output is made from the player's own game file: it stays on his computer.
"""
import argparse
import os
import sys
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from mips import flow, n64_emit, vr4300  # noqa: E402
from mips.n64_code import Cartridge  # noqa: E402
from mips.n64_finder import N64Program  # noqa: E402
from n64 import homebrew  # noqa: E402
from n64.n64_rom import NotARom, Rom  # noqa: E402

HEAD = "/* Made by tools/n64/recompile.py from the player's own game: never publish it. */\n"
PER_FILE = 60       # functions: several cores compile the files, and code found later changes only a few of them


def read_missed(path):
    """[(file offset, address, bytes)] from the list the program keeps: "n64 ram <address> 0 <address> <offset and size>"."""
    try:
        with open(path, encoding='utf-8', errors='replace') as f:
            lines = f.read().splitlines()
    except OSError:
        return []
    found = []
    for line in lines:
        w = line.split()
        if len(w) != 6 or w[:2] != ['n64', 'ram'] or len(w[5]) != 16:
            continue
        try:
            address, offset, size = int(w[2], 16), int(w[5][:8], 16), int(w[5][8:], 16)
        except ValueError:
            continue
        if (offset, address, size) not in found:
            found.append((offset, address, size))
    return found


def programs(rom, missed=()):
    """([(name, program)], what was found, in words)"""
    if homebrew.is_libdragon(rom.data):
        entry, segments = homebrew.program(rom.data)
        if entry is None:
            return [], f'homebrew made with libdragon, but {segments}: it is interpreted'
        prog = N64Program(vr4300.VR4300, [flow.Piece(s.address, s.data) for s in segments], [entry]).find()
        what = f'homebrew made with libdragon: {len(prog.functions)} functions'
        return [('main', prog)], what + ('' if prog.complete else '; a limit was reached, the rest is interpreted')
    found = Cartridge(rom.data, missed).find()
    pieces = [(f'{p.offset:x}_{p.address:08x}', p.program) for p in found.pieces if p.functions]
    return pieces, (f'{len(pieces)} pieces of code with {sum(len(p.functions) for _, p in pieces)} functions; '
                    f'{len(found.homeless)} more whose address is not known yet' + ('' if found.complete else '; a limit was reached'))


def write_if_changed(path, text):
    try:
        with open(path, encoding='utf-8') as f:
            if f.read() == text:
                return
    except OSError:
        pass
    with open(path, 'w', encoding='utf-8', newline='\n') as f:
        f.write(text)


def library(data, name, out_dir, missed=None):
    """Writes the C files of a game's library (runtime/n64/n64_library.h). Returns (files, what was found, in words)."""
    rom = Rom(data)
    found, words = programs(rom, read_missed(missed) if missed else ())
    os.makedirs(out_dir, exist_ok=True)
    files = []
    for piece, prog in found:
        for file, text in n64_emit.write(prog, piece, PER_FILE).items():
            files.append(os.path.join(out_dir, f'{name}_{file}'))
            write_if_changed(files[-1], HEAD + text)
    rows = ''.join(f'&n64_piece_{p}, ' for p, _ in found)
    files.append(os.path.join(out_dir, f'{name}_index.c'))
    write_if_changed(files[-1], f'{HEAD}#include "n64_library.h"\n' + ''.join(f'extern const N64Piece n64_piece_{p};\n' for p, _ in found)
                     + f'static const N64Piece* const s_pieces[] = {{ {rows}0 }};\n'
                     f'const N64Game* n64_{name}(uint32_t abi)\n{{\n'
                     f'    static const N64Game g = {{ N64_LIBRARY_ABI, {len(data)}, 0x{zlib.crc32(data):08X}u, {len(found)}, s_pieces }};\n'
                     '    return abi == N64_LIBRARY_ABI ? &g : 0;\n}\n')
    return files, f'{words}; {len(files)} files'


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('game', nargs='?', type=Path)
    ap.add_argument('folder', nargs='?', type=Path)
    ap.add_argument('--missed', type=Path, help='the list of code the console had to interpret')
    ap.add_argument('--interpreter', type=Path, metavar='FILE', help='write the interpreter, nothing else')
    ap.add_argument('--report', action='store_true', help='also list the functions')
    a = ap.parse_args()
    if a.interpreter:
        write_if_changed(a.interpreter, n64_emit.interpreter())
        os.utime(a.interpreter)
        return
    if not a.folder:
        ap.error('a game file and a folder are needed')
    try:
        data = a.game.read_bytes()
        print(library(data, 'game', a.folder, a.missed)[1])
    except (NotARom, OSError) as e:
        sys.exit(f'{a.game.name}: {e}')
    if a.report:
        for name, prog in programs(Rom(data))[0]:
            for f in prog.functions:
                lo, hi = prog.span(f)
                print(f'{name} {lo:08x} {hi - lo}')


if __name__ == '__main__':
    main()
