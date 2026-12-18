#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The layout of an installed disc's code, for telling another version of a game apart from the
supported one: what a player's report carries instead of the code itself.

  RECOMP_GAME=<game> python tools/layout_report.py GAMEID --out layout.txt
  RECOMP_GAME=<game> python tools/layout_report.py --all --out layout.txt
  python tools/layout_report.py --help

When a player's disc is another revision of a supported game (same game ID, different code),
the recipe's addresses don't fit it and its build fails. Adding that revision needs to know how
its code differs from the supported one. The code itself can't be sent (it is the game's), so
this writes only facts about where things are, worked out on the player's PC from their disc:

  disc       game ID, disc number, revision (sys/boot.bin)
  file       path, size and SHA-1 of main.dol and of each code module the recipe names
  dol        main.dol's entry point, .bss and section table (file offset, address, size)
  rel        a module's header: id, version, section table, .bss size, its imports with the
             number of relocations against each module
  function   one line per function the analysis finds (the recompiler's own, tools/analyze.py):
             its address (main.dol) or offset from the module's code start, its size, and
             Dolphin's signature checksum of its instructions (tools/sigdb.py: the opcodes with
             registers kept and every address, offset and constant masked out, the same hash
             Dolphin's signature database uses). A checksum is 32 bits from a whole function:
             the instructions can't be read back from it, but the same function in two
             versions has the same size and checksum wherever it was moved to.

tools/layout_compare.py compares two of these (a player's and one made from the supported
disc) and says what moved where and which functions changed.

The build writes one automatically when reading a disc's code fails (tools/build_game_code.py),
next to the build log; the hub puts it into the report it offers to send (runtime/
crash_report.cpp). --all: every release of the game installed here.

Each recipe also keeps one of its releases' own, layout_<game id>.txt (made from the
supported disc with this script): when a player has another revision of that disc, the
experimental recipe made on their PC carries over the supported recipe's addresses wherever
the code is the same (tools/variant_recipe.py).

Format: one fact per line, "kind key=value ..." (values without spaces), "#" comments.
"""
import argparse
import hashlib
import os
import struct
import sys
import time

if __name__ == '__main__' and ('-h' in sys.argv or '--help' in sys.argv):
    print(__doc__)
    sys.exit(0)
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from analyze import find_functions                   # noqa: E402
from dol import Dol, Section                         # noqa: E402
from rso import Image                                # noqa: E402
from sigdb import checksum                           # noqa: E402
import lz                                            # noqa: E402
import cvm                                           # noqa: E402
import rel_link                                      # noqa: E402

FORMAT = 1   # bumped when a line's meaning changes (tools/layout_compare.py checks it)


def sha1(data):
    return hashlib.sha1(data).hexdigest()


def disc_lines(data_dir):
    """sys/boot.bin: the game ID, disc number and revision (bytes 0-7)."""
    with open(os.path.join(data_dir, 'sys', 'boot.bin'), 'rb') as fp:
        head = fp.read(8)
    return [f'disc id={head[:6].decode("ascii", "replace")} disc={head[6]} revision={head[7]}']


def file_line(path, raw, packed=None):
    extra = f' compression={packed}' if packed else ''
    return f'file path={path} size={len(raw)} sha1={sha1(raw)}{extra}'


def dol_lines(dol):
    out = [f'dol entry={dol.entry:08x} bss={dol.bss_addr:08x} bss_size={dol.bss_size:x}']
    for s in dol.sections:
        if s.embedded:
            continue   # (a program inside a section: its container is listed)
        name = ('T' if s.index < 7 else 'D') + str(s.index if s.index < 7 else s.index - 7)
        out.append(f'dol_section name={name} offset={s.offset:x} addr={s.addr:08x} size={s.size:x}')
    return out


def function_lines(an, funcs, begin, end, relative):
    """One line per function in [begin, end): address (or +offset from begin), size, checksum."""
    out = []
    for f in sorted(funcs, key=lambda f: f.start):
        if not begin <= f.start < end or f.end <= f.start:
            continue
        words = [an.words.get(a, 0) for a in range(f.start, f.end, 4)]
        where = f'+{f.start - begin:x}' if relative else f'{f.start:08x}'
        out.append(f'function at={where} size={f.end - f.start:x} sum={checksum(words):08x}')
    return out


def rel_header_lines(raw):
    """A .rel module's header (OSModuleHeader), section table and imports, as facts."""
    mid, _, _, nsec, secoff, _, _, version, bss = struct.unpack_from('>9I', raw, 0)
    rel_off, imp_off, imp_size = struct.unpack_from('>3I', raw, 0x24)
    out = [f'rel id={mid} version={version} sections={nsec} bss_size={bss:x}']
    for i in range(nsec):
        off, size = struct.unpack_from('>II', raw, secoff + 8 * i)
        if off or size:
            out.append(f'rel_section index={i} offset={off & ~1:x} size={size:x} exec={off & 1}')
    for i in range(imp_size // 8):
        imp_mod, off = struct.unpack_from('>II', raw, imp_off + 8 * i)
        # relocations: 8-byte entries up to R_DOLPHIN_END (type 203)
        n = 0
        while off + 8 <= len(raw) and raw[off + 2] != rel_link.R_DOLPHIN_END:
            n += 1
            off += 8
        out.append(f'rel_import module={imp_mod} relocations={n}')
    out.append(f'rel_tables relocations_at={rel_off:x} imports_at={imp_off:x}')
    return out


def module_lines(data_dir, spec):
    """A module the recipe names: its file, header, and functions as offsets from its code
    start, linked at the supported release's addresses (the analysis needs code with its
    branches resolved; where this disc's game really puts it doesn't change the checksums,
    which mask addresses out). data_dir: the install."""
    name = spec['file']
    path, _, inner = name.partition(':')
    full = os.path.join(data_dir, *path.split('/'))
    if not os.path.exists(full):
        return [f'missing path={name}']
    raw = cvm.read(full, inner) if inner else open(full, 'rb').read()
    out = [file_line(name, raw)]
    packed = lz.is_lz10(raw)
    if packed:
        raw = lz.decompress(raw)
        out.append(f'unpacked path={name} size={len(raw)} sha1={sha1(raw)}')
    if name.lower().endswith('.rso'):
        return out   # (the HOME menu module: its file is enough to tell it apart)
    out += rel_header_lines(raw)
    try:
        linked = rel_link.link(raw, int(spec['base'], 16), int(spec['bss'], 16))
        begin, end, img = linked.code_range()
        data = [(a, bytes(d)) for _, a, s, x, d in linked.sections if s and not x and d is not None]
        how = 'linked'
    except (ValueError, struct.error, IndexError, KeyError, OverflowError) as e:
        # this version doesn't link that way: its code sections as they are in the file
        print(f'layout_report: {name} did not link ({e}); using its unlinked code', file=sys.stderr)
        _, _, _, nsec, secoff = struct.unpack_from('>5I', raw, 0)
        secs = [struct.unpack_from('>II', raw, secoff + 8 * i) for i in range(nsec)]
        code = [(off & ~1, size) for off, size in secs if off & 1 and size]
        lo, hi = min(o for o, _ in code), max(o + s for o, s in code)
        begin, end, img, data, how = 0x80000000 + lo, 0x80000000 + hi, raw[lo:hi], [], 'unlinked'
    datas = [Section('data', i, 0, a, d) for i, (a, d) in enumerate(data, start=2)]
    an, funcs = find_functions(Image(Section('text', 1, 0, begin, img), datas), [begin])
    funcs = [f for f in funcs if begin <= f.start < end]
    out.append(f'functions of={name} count={len(funcs)} code_size={end - begin:x} as={how}')
    return out + function_lines(an, funcs, begin, end, relative=True)


def disc_layout(data_dir, label, module_specs):
    """Every line for one install: its disc, main.dol and the modules module_specs name
    (recipe "module"/"modules" entries: file, compression, base, bss). label: the comment
    line's name for it."""
    out = [f'# {label}'] + disc_lines(data_dir)
    raw = open(os.path.join(data_dir, 'sys', 'main.dol'), 'rb').read()
    out.append(file_line('sys/main.dol', raw))
    dol = Dol(raw)
    out += dol_lines(dol)
    an, funcs = find_functions(dol, ())
    lines = []
    for s in dol.text:
        lines += function_lines(an, funcs, s.addr, s.end, relative=False)
    out.append(f'functions of=sys/main.dol count={len(lines)}')
    out += lines
    for spec in module_specs:
        out += module_lines(data_dir, spec)
    return out


def report(region):
    """Every line for one installed release."""
    specs = ([region.module()] if region.module() else []) + list(region.recipe_modules())
    return disc_layout(region.data_dir(), f'{region.game_id} ({region.name})', specs)


def header_lines():
    return ['# RecompArch layout report (tools/layout_report.py): addresses, sizes and checksums, no code',
            f'layout format={FORMAT}']


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('game_id', nargs='?', help='the release (its disc game ID), installed here')
    ap.add_argument('--all', action='store_true', help='every release of the game installed here')
    ap.add_argument('--out', required=True, help='the file to write')
    a = ap.parse_args()
    from regions import REGIONS, by_id
    if a.all:
        regions = [r for r in REGIONS if r.data_dir()]
    elif a.game_id:
        regions = [by_id(a.game_id)]
    else:
        ap.error('give a game ID or --all')
    t0 = time.time()
    lines = header_lines()
    for r in regions:
        if not r.data_dir():
            lines.append(f'# {r.game_id}: not installed')
            continue
        lines += report(r)
    tmp = a.out + '.tmp'
    # (its folder may not be there yet: a build that failed before writing the library)
    os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
    with open(tmp, 'w', encoding='utf-8', newline='\n') as fp:
        fp.write('\n'.join(lines) + '\n')
    os.replace(tmp, a.out)
    print(f'layout_report: {len(lines)} lines to {a.out} in {time.time() - t0:.0f} s')
    return 0


if __name__ == '__main__':
    sys.exit(main())
