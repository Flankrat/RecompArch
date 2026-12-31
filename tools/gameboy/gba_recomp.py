#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Recompiles a Game Boy Advance game's ROM code into C.

It finds the code by following the program from its start (tools/arm/flow.py: jumps, calls, switch
tables, and addresses of code that the ROM holds). What it can't see that way is noted by the running
game (runtime/retro/retro_code.h) and given back with --missed. Code that runs from RAM isn't compiled
yet; the interpreter runs it.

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
import array
import os
import sys
import zlib

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
from arm import emit_blocks, flow, isa  # noqa: E402

ROM = 0x08000000
MAX_ROM = 0x02000000
AROUND = 0x8000         # find_code: how far from known code more is looked for
MOST_ROUNDS = 12        # find_code: how often that may lead further away (real games: 3 or 4 times)

HEAD = ('/* Made by tools/gameboy/gba_recomp.py from the player\'s own game: never publish it. */\n'
        '#include "gba_abi.h"\n\n')


def write_if_changed(path, text):
    """(a file that stays as it was isn't compiled again)"""
    try:
        with open(path, encoding='utf-8') as f:
            if f.read() == text:
                return
    except OSError:
        pass
    with open(path, 'w', encoding='utf-8', newline='\n') as f:
        f.write(text)


def read_missed(path):
    """The game's list of code that ran uncompiled: [(ROM offset, thumb)]. A line that can't be read
    is skipped: the list only ever makes more code compiled."""
    places = []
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
        except ValueError:
            continue
    return places


def _pointed_to(rom):
    """Places a word anywhere in the ROM points to, where an instruction stands that saves the return address (Thumb's PUSH
    with LR, ARM's STMDB SP! with LR): the functions in tables, which no instruction names. Pictures and sound hold such a
    word by chance hardly ever, and then it costs a little space."""
    words = array.array('I', rom[:len(rom) & ~3])
    if sys.byteorder != 'little':
        words.byteswap()
    places = set()
    for at in {w - ROM for w in words if ROM <= w < ROM + len(rom) - 4}:
        if at & 1:
            if rom[at] == 0xB5:                                 # (at - 1: the instruction's lower byte)
                places.add((ROM + at - 1, True))
        elif not at & 3 and rom[at + 1] & 0x40 and rom[at + 2:at + 4] == b'\x2d\xe9':
            places.add((ROM + at, False))
    return places


def _begins(rom, address, thumb):
    """An instruction that saves the return address stands there (see _pointed_to): most functions begin like that"""
    at = address - ROM
    return rom[at + 1:at + 2] == b'\xb5' if thumb else rom[at + 2:at + 4] == b'\x2d\xe9' and rom[at + 1] & 0x40 != 0


def _where_code_is(places, end):
    """[[first address, address behind it]]: the parts of the cartridge around these addresses"""
    parts = []
    for page in sorted({a // AROUND for a in places}):
        first, behind = max(ROM, (page - 1) * AROUND), min(end, (page + 2) * AROUND)
        if parts and first <= parts[-1][1]:
            parts[-1][1] = behind
        else:
            parts.append([first, behind])
    return parts


def _nothing_yet(rom):
    """emit_blocks.Code of a cartridge, with no instruction in it"""
    rom16, rom32 = array.array('H', rom[:len(rom) & ~1]), array.array('I', rom[:len(rom) & ~3])
    if sys.byteorder == 'big':
        rom16.byteswap()
        rom32.byteswap()
    # (aligned addresses of the cartridge; None outside it)
    return emit_blocks.Code(lambda a: rom16[(a - ROM) >> 1] if 0 <= a - ROM < 2 * len(rom16) else None,
                            lambda a: rom32[(a - ROM) >> 2] if 0 <= a - ROM < 4 * len(rom32) else None, isa.V4T)


def find_code(rom, missed=()):
    """-> emit_blocks.Code with what can be found in the ROM.

    The finder (tools/arm/flow.py) also reads every place between known functions as if it were code, for functions that
    nobody calls by a fixed address. Most of a large cartridge is pictures and sound, and reading that too
    took minutes and found nothing real. So a large one is shown to it in parts: around the start and what the ROM's tables point
    to; calls that leave these parts make more of them, until nothing new comes. What lies further away, if there is any,
    the running game notes (--missed).

    What is read between functions is often a piece of a picture that happens to look like code, and its calls and addresses lead anywhere: each of
    them made the parts grow, the new part held more of the same, and a game of 32 MB kept the finder busy for a quarter of an hour. So
    from there on they count only when they lead to where a function begins as most do.

    A word of zeros is an instruction (it does nothing), and cartridges are filled up with megabytes of them. A chance number that
    leads there must not make the parts grow by a page a round: zeros count as no code here."""
    end = ROM + len(rom)
    whole = flow.Image([flow.Segment(ROM, rom, code=True)])
    code = _nothing_yet(rom)
    if len(rom) <= 8 * AROUND:
        code.take(flow.discover(whole, [(ROM, False)], isa.V4T))
    else:
        entries, named, between, asked, rounds = {(ROM, False)} | _pointed_to(rom), set(), False, 0, 0
        while True:
            still = asked == len(entries) + len(named)      # nothing new leads out of the parts
            if between and still or rounds == MOST_ROUNDS + 4:
                break               # (so many rounds: no game, but a file made to keep this busy. What wasn't found is interpreted)
            # (what lies between functions last: that takes the longest)
            between = between or still or rounds >= MOST_ROUNDS
            asked, rounds = len(entries) + len(named), rounds + 1
            parts = _where_code_is([a for a, _ in entries] + [*named, *(a for part in code.insns.values() for a, i in part.items() if i.word)], end)
            image = flow.Image([flow.Segment(first, rom[first - ROM:behind - ROM], code=True) for first, behind in parts])
            program = flow.discover(image, sorted(entries), isa.V4T, gaps=between)
            code.take(program)
            leaving = {to for f in program.functions.values() for to in f.leaves_to()
                        if ROM <= to[0] < end and not image.is_code(to[0]) and whole.read(to[0], 2 if to[1] else 4)}
            # (an odd number that is an address of the cartridge: a Thumb function, however it begins. The finder decides)
            words = {whole.read(a, 4) or 0 for f in program.functions.values() for a in f.literals}
            new = {w for w in words if w & 1 and ROM <= w < end and not image.is_code(w)}
            if between:
                leaving, new = {to for to in leaving if _begins(rom, *to)}, set()   # (_pointed_to knew the good ones among the addresses)
            entries |= leaving
            named |= new
    code.follow((ROM + place, thumb) for place, thumb in missed)
    return code


def recompile(rom, name, out_dir, missed=(), max_function=1500, per_file=6000, every=False, code=None):
    """Writes the C files; returns (files, Code, groups). every: code for tests, which stops after every
    instruction. code: find_code()'s answer, if the caller has it already.
    The Blood program does all of this where it can (tools/blood_gba.py); what is below is what it is tested against."""
    import blood_gba
    python = lambda: python_recompile(rom, name, out_dir, missed, max_function, per_file, every, code)
    return code is None and blood_gba.recompile(rom, name, out_dir, HEAD, missed, max_function, per_file, every, AROUND, MOST_ROUNDS,
                                                _nothing_yet(rom), python) or python()


def python_recompile(rom, name, out_dir, missed=(), max_function=1500, per_file=6000, every=False, code=None):
    """recompile(), step by step (what flow.py and emit_blocks.py can leave to the Blood program they still do)"""
    code = code or find_code(rom, missed)
    head = ('#define GBA_EVERY\n' if every else '') + HEAD
    groups = code.groups(max_function)
    symbol = lambda a, t: f'{name}_{emit_blocks.name_of(a, t)}'
    os.makedirs(out_dir, exist_ok=True)
    names = [symbol(g[0], thumb) for thumb, g in groups]
    header = f'{name}_code.h'
    write_if_changed(os.path.join(out_dir, header), head + ''.join(f'ARM_FUNCTION({n});\n' for n in names))
    files, text, size, longest = [], [], 0, 1

    def flush():
        nonlocal text, size, longest
        if size:
            path = os.path.join(out_dir, f'{name}_{len(files)}.c')
            write_if_changed(path, f'{head}#include "{header}"\n\nstatic const uint8_t s_thumb[{longest}] = '
                                   f'{{ [0 ... {longest - 1}] = 1 }};\n\n' + ''.join(text))
            files.append(path)
        text, size, longest = [], 0, 1
    for (thumb, g), n, function in zip(groups, names, emit_blocks.emit_all(code, groups, symbol)):
        text.append(function)
        text.append(f'static const uint32_t {n}_at[] = {{ {", ".join(hex(a - ROM) for a in g)} }};\n'
                    f'const RetroFunc {n}_entry = {{ (RetroFn){n}, {n}_at, {"s_thumb" if thumb else "0"}, {len(g)} }};\n\n')
        size += len(g)
        longest = max(longest, len(g))
        if size >= per_file:
            flush()
    flush()
    index = head + ''.join(f'extern const RetroFunc {n}_entry;\n' for n in names)
    index += f'\nstatic const RetroFunc* const s_funcs[] = {{ {", ".join(f"&{n}_entry" for n in names) or "0"} }};\n'
    index += (f'const GbaGame* gba_{name}(void)\n{{\n    static const GbaGame g = {{ GBA_ABI, {len(rom)}, {zlib.crc32(rom):#010x}, '
              f'{len(names)}, s_funcs, {len(code)} }};\n    return &g;\n}}\n')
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
    arm, thumb = code.counts()
    print(f'{len(code)} instructions in {len(groups)} functions ({arm} ARM, {thumb} Thumb); '
          f'{len(files)} files')


if __name__ == '__main__':
    main()
