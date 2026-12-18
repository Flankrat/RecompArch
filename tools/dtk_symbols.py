# SPDX-License-Identifier: GPL-2.0-or-later
"""Symbols from a decompilation project (decomp-toolkit "dtk" config) for a recipe, and their use.

  python tools/dtk_symbols.py import <dtk config folder> <recipe symbols folder> <install folder>
  python tools/dtk_symbols.py --help

Many GameCube/Wii decompilation projects (github.com/doldecomp, ...) keep, per game version,
a config folder made by decomp-toolkit: symbols.txt for main.dol and rels/<module>/symbols.txt
for each .rel module, lines like

  strcpy = .text:0x803FA280; // type:function size:0xC0
  fn_91_70 = .text:0x00000070; // type:function size:0x18C8      (a module: section offset)

"import" turns the functions of such a folder into a recipe's compact symbol files:
  <recipe>/symbols/main.txt         "# text <addr> <size>" per main.dol code section (the
                                    layout the symbols are for), then "ADDR SIZE NAME"
  <recipe>/symbols/rels/<name>.txt  "# sha1 <the .rel's SHA-1>" (from the install: only that
                                    exact file gets them), then "SECTION OFFSET SIZE NAME"
Names that are only placeholders (fn_80004000, fn_91_70, ...) are written as "-": the
function start still counts (exact boundaries), the name doesn't.

The build uses them (tools/build_generated.py, tools/rel_modules.py, tools/recomp.py):
  - every function start seeds the function analysis, so boundaries are the decompilation's;
  - names go into functions.json ("name") and into the generated C++ function names
    (fn_803FA280_strcpy), so crash reports and debuggers show what the game was doing.
main.txt applies to every release whose main.dol has the same code sections (a modded disc
built on the same version too); a module's file only to the same file.

Recipe: "symbols": "symbols" (the folder, relative to the recipe). Brawl's come from
doldecomp/brawl (CC0), config/RSBE01_02.
"""
import hashlib
import json
import os
import re
import struct
import sys

LINE = re.compile(r'^(\S+) = (\.\w+):0x([0-9A-Fa-f]+); // (.*)$')
PLACEHOLDER = re.compile(r'^(fn|func|lbl|zz|sub)_[0-9A-Fa-f_]+$')


def read_dtk(path):
    """[(section, address or offset, size, name or '-')] of the functions in a dtk symbols.txt."""
    out = []
    for ln in open(path, encoding='utf-8'):
        m = LINE.match(ln.strip())
        if not m or 'type:function' not in m.group(4):
            continue
        size = re.search(r'size:0x([0-9A-Fa-f]+)', m.group(4))
        name = m.group(1)
        out.append((m.group(2), int(m.group(3), 16), int(size.group(1), 16) if size else 0,
                    '-' if PLACEHOLDER.match(name) else name))
    return out


def dol_text_sections(dol_bytes):
    """[(address, size)] of a main.dol's code sections."""
    return [(struct.unpack_from('>I', dol_bytes, 0x48 + 4 * i)[0], struct.unpack_from('>I', dol_bytes, 0x90 + 4 * i)[0])
            for i in range(7) if struct.unpack_from('>I', dol_bytes, 0x90 + 4 * i)[0]]


def do_import(config, out, install):
    """Writes the recipe's symbol files from a dtk config folder (see the module doc)."""
    os.makedirs(os.path.join(out, 'rels'), exist_ok=True)
    dol = open(os.path.join(install, 'sys', 'main.dol'), 'rb').read()
    funcs = read_dtk(os.path.join(config, 'symbols.txt'))
    with open(os.path.join(out, 'main.txt'), 'w', encoding='utf-8', newline='\n') as fp:
        for a, s in dol_text_sections(dol):
            fp.write(f'# text {a:08X} {s:X}\n')
        for _, a, s, n in sorted(funcs, key=lambda f: f[1]):
            fp.write(f'{a:08X} {s:X} {n}\n')
    named = sum(1 for f in funcs if f[3] != '-')
    print(f'main.dol: {len(funcs)} functions, {named} named')
    # the modules: matched with the install's .rel files by name
    rels = {}
    for folder, _, names in os.walk(install):
        for n in names:
            if n.lower().endswith('.rel'):
                rels.setdefault(os.path.splitext(n)[0], os.path.join(folder, n))
    total = total_named = 0
    rel_dir = os.path.join(config, 'rels')
    for mod in sorted(os.listdir(rel_dir)) if os.path.isdir(rel_dir) else []:
        src = os.path.join(rel_dir, mod, 'symbols.txt')
        if not os.path.exists(src) or mod not in rels:
            continue
        funcs = read_dtk(src)
        sha = hashlib.sha1(open(rels[mod], 'rb').read()).hexdigest()
        with open(os.path.join(out, 'rels', mod + '.txt'), 'w', encoding='utf-8', newline='\n') as fp:
            fp.write(f'# sha1 {sha}\n')
            for sec, o, s, n in sorted(funcs, key=lambda f: (f[0], f[1])):
                fp.write(f'{sec} {o:X} {s:X} {n}\n')
        total += len(funcs)
        total_named += sum(1 for f in funcs if f[3] != '-')
    print(f'modules: {total} functions, {total_named} named')


# ---------------------------------------------------------------- used by the build

def recipe_folder():
    """The recipe's symbol folder, or None (recipe "symbols")."""
    from game_config import CONFIG, game_file
    rel = CONFIG.get('symbols')
    return game_file(*rel.split('/')) if rel else None


def main_symbols(dol_bytes):
    """{address: (size, name or None)} for a main.dol with the code sections the symbols are
    for, else {}."""
    folder = recipe_folder()
    path = folder and os.path.join(folder, 'main.txt')
    if not path or not os.path.exists(path):
        return {}
    want, out = [], {}
    for ln in open(path, encoding='utf-8'):
        if ln.startswith('# text '):
            _, _, a, s = ln.split()
            want.append((int(a, 16), int(s, 16)))
        elif ln.strip() and not ln.startswith('#'):
            a, s, n = ln.split(None, 2)
            out[int(a, 16)] = (int(s, 16), None if n.strip() == '-' else n.strip())
    have = set(dol_text_sections(dol_bytes))
    return out if all(t in have for t in want) else {}


def module_symbols(name, rel_bytes):
    """[(section name, offset, size, name or None)] for a module's .rel when it is the file the
    symbols are for, else []."""
    folder = recipe_folder()
    path = folder and os.path.join(folder, 'rels', name + '.txt')
    if not path or not os.path.exists(path):
        return []
    lines = open(path, encoding='utf-8').read().splitlines()
    if not lines or lines[0] != '# sha1 ' + hashlib.sha1(rel_bytes).hexdigest():
        return []
    out = []
    for ln in lines[1:]:
        sec, o, s, n = ln.split(None, 3)
        out.append((sec, int(o, 16), int(s, 16), None if n == '-' else n))
    return out


def symbols_stamp():
    """A hash of the recipe's symbol files (redo what used them when they change)."""
    folder = recipe_folder()
    if not folder or not os.path.isdir(folder):
        return ''
    h = hashlib.sha1()
    for root, _, names in sorted(os.walk(folder)):
        for n in sorted(names):
            h.update(n.encode())
            h.update(open(os.path.join(root, n), 'rb').read())
    return h.hexdigest()


def apply_names(funcs, names):
    """Sets "name" in functions.json entries from {start: name}; returns how many."""
    hits = 0
    for f in funcs:
        n = names.get(f['start'])
        if n:
            f['name'] = n
            hits += 1
    return hits


def main(argv):
    if len(argv) < 4 or argv[0] != 'import' or '--help' in argv:
        print(__doc__)
        return 0
    do_import(argv[1], argv[2], argv[3])
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
