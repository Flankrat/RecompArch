# SPDX-License-Identifier: GPL-3.0-or-later
"""Function names and starts for main.dol from symbol map files (CodeWarrior / Dolphin .map).

  python tools/symbol_maps.py check <file.map> <main.dol>    what the build would take from it
  python tools/symbol_maps.py --help

Where the build looks (tools/build_generated.py, all optional, first one wins per address):
  1. the recipe's decompilation symbols (recipe "symbols", tools/dtk_symbols.py)
  2. .map files in the recipe's symbol folder (only maps whose licence allows them there)
  3. .map files on the disc (files/**/*.map): about a hundred retail GameCube and Wii discs
     shipped the linker's map by mistake, with every function's name
  4. .map files in out/<game ID>/maps/ (never committed): any map the user has, e.g. a
     community one (Dolphin "Save Symbol Map", github.com/riptl/wii-symbols, ...)

Formats read: a CodeWarrior linker map ("<section> section layout", then lines
"<offset> <size> <address> [<alignment>] <name> [<object file>]"), Dolphin's .map, which is
the same layout, and riptl/wii-symbols' lists ("pos=<address> len=<size> sym=<name>"; that
repository states no licence, so its files only go in out/<id>/maps/). Only the code
sections (.init, .text) are taken; section symbols (".text") and placeholder names
(zz_/fn_/sub_<hex>) give a start but no name.

A map made for another version of the game would put function starts in the wrong places,
so a map is only used when it fits this main.dol: at least 90% of its code addresses inside
main.dol's code sections, and at least 70% of those right after the end of another function
(blr, an unconditional branch, padding) or at a section's start. Others are skipped with a
message.
"""
import glob
import os
import re
import struct
import sys

HEX = re.compile(r'^[0-9A-Fa-f]{1,8}$')
PLACEHOLDER = re.compile(r'^(fn|func|lbl|zz|sub)_[0-9A-Fa-f_]+$')
CODE_SECTIONS = ('.init', '.text')
POS_LINE = re.compile(r'^pos=([0-9A-Fa-f]{8}) len=(\d+) sym=(\S+)')


def read_map(path):
    """{address: (size, name or None)} of the code symbols in a .map file."""
    out = {}
    section = None   # None: no section headers seen (take every line)
    with open(path, 'rb') as fp:
        raw = fp.read()
    # PowerShell's ">" writes UTF-16
    text = raw.decode('utf-16') if raw[:2] in (b'\xff\xfe', b'\xfe\xff') else raw.decode('utf-8', 'replace')
    lines = text.splitlines()
    for line in lines:
        # riptl/wii-symbols' lists: "pos=<address> len=<size> sym=<name>"
        m = POS_LINE.match(line)
        if m:
            addr, size, name = int(m.group(1), 16), int(m.group(2)), m.group(3)
            if addr >= 0x80000000 and not addr & 3 and addr not in out:
                out[addr] = (size, None if PLACEHOLDER.match(name) else name)
            continue
        m = re.match(r'^\s*(\.?\w+) section layout', line)
        if m:
            section = m.group(1)
            continue
        if section is not None and section not in CODE_SECTIONS:
            continue
        # "__RAS_<function>_begin/_end (entry of <function>)": the OS's restartable atomic sequence
        # markers (OSDisableInterrupts' mfmsr/mtmsr), labels inside the function that nothing
        # branches to, not functions. Taken as a start, _end cut OSDisableInterrupts in two (the
        # Ocarina multi-pack's MultiBootSystem.map: it lost its last two words, so the SDK finder
        # didn't know it, nor DSPAddTask by its calls, and the AX frame ends stayed the game's).
        # Other "entry of" labels stay starts: they are real entry points (_savegpr_N, Animal
        # Crossing's NES emulator's handlers) that the game's code calls or jumps to
        if '(entry of ' in line and re.search(r'\s__RAS_\w+\s', line):
            continue
        parts = line.split()
        if len(parts) < 4 or not all(HEX.match(p) for p in parts[:3]):
            continue
        size, addr = int(parts[1], 16), int(parts[2], 16)
        # "[<alignment>] <name> [<object file>]": the alignment is a small decimal number
        rest = parts[3:]
        if len(rest) > 1 and rest[0].isdigit() and len(rest[0]) <= 2:
            rest = rest[1:]
        name = rest[0]
        if addr < 0x80000000 or addr & 3:
            continue
        if name.startswith('.') or PLACEHOLDER.match(name):
            name = None
        if addr not in out or (out[addr][1] is None and name):
            out[addr] = (size, name)
    return out


def text_sections(dol_bytes):
    """[(address, size)] of a main.dol's code sections."""
    return [(struct.unpack_from('>I', dol_bytes, 0x48 + 4 * i)[0], struct.unpack_from('>I', dol_bytes, 0x90 + 4 * i)[0])
            for i in range(7) if struct.unpack_from('>I', dol_bytes, 0x90 + 4 * i)[0]]


def fits(symbols, dol_bytes):
    """(fits, why): whether a map's code addresses belong to this main.dol (see the module doc)."""
    secs = text_sections(dol_bytes)
    offs = [struct.unpack_from('>I', dol_bytes, 4 * i)[0] for i in range(7)]

    def word(a):
        for (s, n), o in zip(secs, offs):
            if s <= a < s + n:
                return struct.unpack_from('>I', dol_bytes, o + a - s)[0]
        return None

    addrs = list(symbols)
    if not addrs:
        return False, 'no code symbols'
    inside = [a for a in addrs if any(s <= a < s + n for s, n in secs)]
    if len(inside) < 0.9 * len(addrs):
        return False, f'only {len(inside)} of {len(addrs)} code addresses are in main.dol\'s code'
    starts = {s for s, _ in secs}
    good = 0
    for a in inside:
        prev = word(a - 4)
        # after a function's end: blr, an unconditional b, padding; or a section's start
        if a in starts or prev in (0x4E800020, 0, 0x60000000) or (prev is not None and prev >> 26 == 18 and not prev & 1):
            good += 1
    if good < 0.7 * len(inside):
        return False, f'only {good} of {len(inside)} code addresses look like function starts (another version?)'
    return True, f'{len(inside)} functions, {sum(1 for a in inside if symbols[a][1])} named'


def map_files(region, recipe_symbols):
    """The .map files the build looks at for a release, in order (see the module doc)."""
    found = []
    if recipe_symbols and os.path.isdir(recipe_symbols):
        found += sorted(glob.glob(os.path.join(recipe_symbols, '*.map')))
    files = os.path.join(region.data_dir(), 'files')
    if os.path.isdir(files):
        for folder, _, names in os.walk(files):
            found += sorted(os.path.join(folder, n) for n in names if n.lower().endswith('.map'))
    local = region.out('maps')
    if os.path.isdir(local):
        found += sorted(glob.glob(os.path.join(local, '*.map')))
    return found


def main_symbols(region, recipe_symbols, dol_bytes, log=print):
    """{address: (size, name or None)} from every map that fits this main.dol (first wins)."""
    out = {}
    for path in map_files(region, recipe_symbols):
        syms = read_map(path)
        ok, why = fits(syms, dol_bytes)
        log(f'{region.game_id}: symbol map {os.path.basename(path)}: ' + (why if ok else f'not used: {why}'))
        if ok:
            for a, (s, n) in syms.items():
                if a not in out or (out[a][1] is None and n):
                    out[a] = (s, n)
    return out


def main(argv):
    if len(argv) != 3 or argv[0] != 'check':
        print(__doc__)
        return 0
    syms = read_map(argv[1])
    ok, why = fits(syms, open(argv[2], 'rb').read())
    print(('fits: ' if ok else 'does not fit: ') + why)
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
