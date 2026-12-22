#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Turns a Nintendo 64 game's code into C, on the player's machine from the player's own file.

  python tools/n64/n64_recompile.py GAME --out FOLDER [--loads LOADS.json]

Writes FOLDER/piece_NNN.c (one per piece of code, tools/n64/n64_code.py), FOLDER/game_code.c (the table of all of
them, which cores/n64/code_table.h reads) and FOLDER/code_map.json. A file whose text didn't change keeps its time,
so a build compiles only what is new. The C needs nothing but cores/n64's headers and a compiler (no C library):
  clang -O2 -ffreestanding -I cores/n64 -c FOLDER/*.c

The result is made from the game, so it stays on the player's machine: never commit or share it.
"""
import argparse
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import n64_code as find_code  # noqa: E402
import n64_flow as mips  # noqa: E402
import n64_rom as rom_file  # noqa: E402


def piece_hash(data):
    """n64_hash in cores/n64/code_table.h."""
    h = 0xCBF29CE484222325
    for i in range(0, len(data) - 3, 4):
        h = (h ^ int.from_bytes(data[i:i + 4], 'big')) * 0x100000001B3 & 0xFFFFFFFFFFFFFFFF
    return h


def piece_c(n, piece):
    out = ['/* Made by tools/n64/n64_recompile.py from the player\'s own game: don\'t share it. */',
           '#include "vr4300_ops.h"', '#include "vr4300_fpu.h"', '#include "code_table.h"', '']
    entries, functions = {}, []
    for number, (start, f) in enumerate(sorted(piece.functions.items())):
        name = f'f_{start:08X}'
        out.append(mips.emit_function(piece.code, f, name))
        words = b''.join(piece.code.word(a).to_bytes(4, 'big') for a in range(start, f.end, 4))
        functions.append(f'    {{ 0x{start:08X}u, 0x{len(words):X}u, 0x{words[:4].hex()}u, 0x{piece_hash(words):016X}ull }},')
        for b in f.blocks:
            if b not in entries or b == start:      # a start wins over a block shared with another function
                entries[b] = number, name
    out += [f'const N64Function n64_functions_{n}[] = {{'] + functions + ['};', f'const N64Entry n64_entries_{n}[] = {{']
    out += [f'    {{ 0x{b:08X}u, {number}, {name} }},' for b, (number, name) in sorted(entries.items())]
    out.append('};')
    return '\n'.join(out) + '\n', len(entries)


def index_c(rows):
    """rows: (start, size, functions, entries) of each piece."""
    out = ['/* Made by tools/n64/n64_recompile.py from the player\'s own game: don\'t share it. */', '#include "code_table.h"', '']
    out += [f'extern const N64Function n64_functions_{n}[];\nextern const N64Entry n64_entries_{n}[];' for n in range(len(rows))]
    out.append('static const N64Piece pieces[] = {')
    out += [f'    {{ 0x{start:08X}u, 0x{size:X}u, n64_functions_{n}, n64_entries_{n}, {functions}, {entries} }},'
            for n, (start, size, functions, entries) in enumerate(rows)]
    out += ['    { 0, 0, 0, 0, 0, 0 }', '};',
            f'const N64GameCode n64_game_code = {{ sizeof(N64Cpu), {len(rows)}, {sum(r[2] for r in rows)}, pieces }};']
    return '\n'.join(out) + '\n'


def write(path, text):
    try:
        with open(path, encoding='utf-8') as f:
            if f.read() == text:
                return
    except OSError:
        pass
    with open(path + '.tmp', 'w', encoding='utf-8', newline='\n') as f:
        f.write(text)
    os.replace(path + '.tmp', path)


def recompile(rom, folder, loads=()):
    """Writes the C; returns (pieces, file names, unplaced)."""
    os.makedirs(folder, exist_ok=True)
    pieces, unplaced = find_code.find(rom, loads)
    rows, names = [], []
    for n, piece in enumerate(pieces):
        text, count = piece_c(n, piece)
        names.append(f'piece_{n:03}.c')
        write(os.path.join(folder, names[-1]), text)
        rows.append((piece.start, piece.end - piece.start, len(piece.functions), count))
    names.append('game_code.c')
    write(os.path.join(folder, 'game_code.c'), index_c(rows))
    write(os.path.join(folder, 'code_map.json'), json.dumps(find_code.to_map(rom, pieces, unplaced), indent=1) + '\n')
    return pieces, names, unplaced


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('game')
    p.add_argument('--out', required=True, metavar='FOLDER')
    p.add_argument('--loads', help='a recording of what the game loaded (n64_code.py)')
    a = p.parse_args()
    try:
        rom = rom_file.load(a.game)
    except rom_file.NotARom as e:
        sys.exit(f'{os.path.basename(a.game)}: {e}')
    loads = json.load(open(a.loads, encoding='utf-8')) if a.loads else ()
    pieces, names, unplaced = recompile(rom, a.out, loads)
    print(f'{rom.title or "game"}: {len(pieces)} pieces, {sum(len(q.functions) for q in pieces)} functions, {len(names)} C files'
          + (f'; {len(unplaced)} runs of code without a known address' if unplaced else ''))


if __name__ == '__main__':
    main()
