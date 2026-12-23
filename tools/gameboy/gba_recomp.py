#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Recompiles a Game Boy Advance game's ROM code into C.

It finds the code by following the program from its start (tools/arm/flow.py: jumps, calls, switch
tables, and addresses of code that the ROM holds). What it can't see that way is noted by the running
game (runtime/retro/retro_code.h) and given back with --missed. So is code that runs from RAM, with a
copy of the memory around it; it is compiled as pieces that are used only while RAM holds those bytes.

Compiled code only ever runs where the console really is at that moment, so data wrongly taken for
code costs a little space and can't make the game go wrong.

Usage:
  python tools/gameboy/gba_recomp.py game.gba --out <folder> [--name game] [--missed <file>]
      [--max-function 1500] [--per-file 6000]
Output: <name>_<n>.c, <name>_index.c (exports `const GbaGame* gba_<name>(void)`), built with
  clang -O2 -ffreestanding -I runtime/gameboy. Files whose text didn't change aren't written
  again, so a rebuild compiles only what changed.
--missed: the game's list (games/<Name>/missed_code.txt); this processor's lines start with arm7.
"""
import argparse
import os
import sys
import zlib

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
from arm import emit_blocks, flow, isa  # noqa: E402
from gameboy.gb_recomp import write_if_changed  # noqa: E402

ROM = 0x08000000
MAX_ROM = 0x02000000

HEAD = ('/* Made by tools/gameboy/gba_recomp.py from the player\'s own game: never publish it. */\n'
        '#include "gba_abi.h"\n\n')


class Missed(list):
    """[(ROM offset, thumb)], and ram: [(address, thumb, first byte's address, bytes)]"""
    ram = ()


def read_missed(path):
    """The game's list of code that ran uncompiled: Missed. A line that can't be read is skipped: the
    list only ever makes more code compiled."""
    places, ram = Missed(), []
    places.ram = ram
    try:
        with open(path, encoding='utf-8', errors='replace') as f:
            lines = f.read().splitlines()
    except OSError:
        return places
    for line in lines:
        w = line.split()
        try:
            if len(w) == 4 and w[:2] == ['arm7', 'rom']:
                places.append((int(w[2], 16), int(w[3], 16) == 1))
            elif len(w) == 6 and w[:2] == ['arm7', 'ram']:
                address, first, data = int(w[2], 16), int(w[4], 16), bytes.fromhex(w[5])
                if first >> 24 in (2, 3) and not first & 3 and first <= address < first + len(data):
                    ram.append((address, int(w[3], 16) == 1, first, data))
        except ValueError:
            continue
    return places


def find_code(rom, missed=()):
    """-> emit_blocks.Code with what can be found in the ROM"""
    image = flow.Image([flow.Segment(ROM, rom, code=True)])
    code = emit_blocks.Code(lambda a: image.read(a, 2), lambda a: image.read(a, 4), isa.V4T)
    code.take(flow.discover(image, [(ROM, False)], isa.V4T))
    code.follow((ROM + place, thumb) for place, thumb in missed)
    return code


def ram_pieces(notes, limit):
    """[(first address, bytes, used flags, Code, group)]: the code in each noted copy of RAM, followed from
    where it was entered. Code that several notes hold is one piece, the longest."""
    found = []
    for address, thumb, first, data in notes:
        image = flow.Image([flow.Segment(first, data, code=True)])
        code = emit_blocks.Code(lambda a, i=image: i.read(a, 2), lambda a, i=image: i.read(a, 4), isa.V4T)
        code.follow([(address, thumb)])
        for state, group in code.groups(limit):
            step = 2 if state else 4
            held = {a + k: data[a + k - first] for a in group for k in range(step)}
            found.append((held, code, (state, group)))
    found.sort(key=lambda f: -len(f[0]))
    out = []
    for held, code, group in found:
        inside = {(a, group[0]) for a in group[1]}
        if any(inside <= places and all(other.get(a) == b for a, b in held.items()) for other, places, _ in out):
            continue
        lo, hi = min(held), max(held) + 1
        piece = lo, bytes(held.get(a, 0) for a in range(lo, hi)), bytes(a in held for a in range(lo, hi)), code, group
        out.append((held, inside, piece))
    return [piece for _, _, piece in out]


def recompile(rom, name, out_dir, missed=(), max_function=1500, per_file=6000, every=False, code=None):
    """Writes the C files; returns (files, Code, groups). every: code for tests, which stops after every
    instruction. code: find_code()'s answer, if the caller has it already"""
    code = code or find_code(rom, missed)
    pieces = ram_pieces(getattr(missed, 'ram', ()), max_function)
    head = ('#define GBA_EVERY\n' if every else '') + HEAD
    groups = code.groups(max_function)
    symbol = lambda a, t: f'{name}_{emit_blocks.name_of(a, t)}'
    places = emit_blocks.places_of(groups, symbol)
    os.makedirs(out_dir, exist_ok=True)
    names = [symbol(g[0], thumb) for thumb, g in groups]
    header = f'{name}_code.h'
    write_if_changed(os.path.join(out_dir, header), head + ''.join(f'ARM_FUNCTION({n});\n' for n in names))
    files, text, size, longest = [], '', 0, 1

    def flush():
        nonlocal text, size, longest
        if size:
            path = os.path.join(out_dir, f'{name}_{len(files)}.c')
            write_if_changed(path, f'{head}#include "{header}"\n\nstatic const uint8_t s_thumb[{longest}] = '
                                   f'{{ [0 ... {longest - 1}] = 1 }};\n\n{text}')
            files.append(path)
        text, size, longest = '', 0, 1
    for (thumb, g), n in zip(groups, names):
        text += emit_blocks.emit(code, (thumb, g), places, name=symbol)
        text += f'static const uint32_t {n}_at[] = {{ {", ".join(hex(a - ROM) for a in g)} }};\n'
        text += f'const RetroFunc {n}_entry = {{ (RetroFn){n}, {n}_at, {"s_thumb" if thumb else "0"}, {len(g)} }};\n\n'
        size += len(g)
        longest = max(longest, len(g))
        if size >= per_file:
            flush()
    flush()
    # (a piece never jumps straight into another: whether that one's bytes are there is looked up each time)
    pieces_text, piece_names = '', []
    for i, (lo, data, used, held, (thumb, g)) in enumerate(pieces):
        n = f'{name}_r{i}_{lo:08x}'
        piece_names.append(n)
        pieces_text += emit_blocks.emit(held, (thumb, g), emit_blocks.places_of([(thumb, g)], lambda a, t: n), name=lambda a, t: n)
        pieces_text += f'static const uint32_t {n}_at[] = {{ {", ".join(hex(a) for a in g)} }};\n'
        pieces_text += f'static const uint8_t {n}_state[] = {{ {", ".join([str(int(thumb))] * len(g))} }};\n'
        pieces_text += f'static const uint8_t {n}_bytes[] = {{ {", ".join(map(str, data))} }};\n'
        pieces_text += f'static const uint8_t {n}_used[] = {{ {", ".join(map(str, used))} }};\n'
        pieces_text += (f'const RetroPiece {n}_piece = {{ {lo:#x}, {len(data)}, {n}_bytes, {n}_used, '
                        f'{{ (RetroFn){n}, {n}_at, {n}_state, {len(g)} }} }};\n\n')
    if pieces:
        path = os.path.join(out_dir, f'{name}_ram.c')
        write_if_changed(path, '#define GBA_RAM\n' + head + pieces_text)
        files.append(path)
    index = head + ''.join(f'extern const RetroFunc {n}_entry;\n' for n in names)
    index += f'\nstatic const RetroFunc* const s_funcs[] = {{ {", ".join(f"&{n}_entry" for n in names) or "0"} }};\n'
    index += ''.join(f'extern const RetroPiece {n}_piece;\n' for n in piece_names)
    index += f'static const RetroPiece* const s_pieces[] = {{ {", ".join(f"&{n}_piece" for n in piece_names) or "0"} }};\n'
    index += (f'const GbaGame* gba_{name}(void)\n{{\n    static const GbaGame g = {{ GBA_ABI, {len(rom)}, {zlib.crc32(rom):#010x}, '
              f'{len(names)}, s_funcs, {len(pieces)}, s_pieces, {len(code) + sum(len(p[4][1]) for p in pieces)} }};\n    return &g;\n}}\n')
    path = os.path.join(out_dir, f'{name}_index.c')
    write_if_changed(path, index)
    files.append(path)
    return files, code, groups


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('rom')
    ap.add_argument('--out', required=True)
    ap.add_argument('--name', default='game')
    ap.add_argument('--missed')
    ap.add_argument('--max-function', type=int, default=1500)
    ap.add_argument('--per-file', type=int, default=6000)
    a = ap.parse_args()
    if not (a.name.isascii() and a.name.isidentifier()):
        ap.error('--name: letters, digits and _ only, and no digit first (it becomes part of the C names)')
    with open(a.rom, 'rb') as f:
        rom = f.read(MAX_ROM + 1)
    if not 0xC0 <= len(rom) <= MAX_ROM:
        sys.exit(f'{a.rom}: not the size of a Game Boy Advance game')
    files, code, groups = recompile(rom, a.name, a.out, read_missed(a.missed) if a.missed else (), a.max_function, a.per_file)
    print(f'{len(code)} instructions in {len(groups)} functions ({len(code.insns[False])} ARM, {len(code.insns[True])} Thumb); '
          f'{len(files)} files')


if __name__ == '__main__':
    main()
