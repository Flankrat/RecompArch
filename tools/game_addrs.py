"""Writes <recipe>/game_addrs.inc: every address in <recipe>/game_addrs.txt in each release.

  python tools/game_addrs.py

The reference release's addresses (the first in recipe.json) are written down; the others are found with tools/region_map.py
(function lists from out/<id>/functions.json, made by tools/build_generated.py). A
function must have the same code in the other release, and a patched or probed
instruction must be the same instruction, or the script stops. A release whose inputs
are not here keeps its column from the existing file.
"""
import json
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import region_map                               # noqa: E402
from regions import REFERENCE, REGIONS, ROOT, Executable   # noqa: E402
from game_config import CONFIG, GAME, game_file            # noqa: E402
from recipes import all_games, display_path, recipe_dir   # noqa: E402

SRC = game_file('game_addrs.txt')   # written-down addresses of the selected game
OUT = game_file('game_addrs.inc')   # generated, included by runtime/game_addrs.h and region.cpp
REL_DIR = display_path(game_file()).replace(os.sep, '/')   # e.g. recipes/wii/blackknight
KINDS = {'func': 'FUNC', 'code': 'CODE', 'data': 'DATA'}


def name_of(parts):
    return parts[0]


def read_list():
    rows = []
    for ln in open(SRC, encoding='utf-8'):
        ln = ln.split('#', 1)[0].strip()
        if not ln:
            continue
        parts = ln.split(None, 3)
        if parts[2].startswith('?'):
            # listed so the runtime compiles, but its address is still to be found
            sys.exit(f'{name_of(parts)}: address not found yet (???????? in {display_path(SRC)})')
        name, kind, addr = parts[0], parts[1], int(parts[2], 16)
        if kind not in KINDS:
            sys.exit(f'{name}: unknown kind {kind}')
        rows.append((name, kind, addr, parts[3] if len(parts) > 3 else ''))
    return rows


def load_inc():
    """game_addrs.inc as [(name, kind, {game ID: address})], in file order."""
    rows = []
    if os.path.exists(OUT):
        for m in re.finditer(r'GAME_ADDR\((\w+),\s*(\w+)((?:,\s*0x[0-9A-F]+)+)\)', open(OUT).read()):
            vals = [int(x, 16) for x in m.group(3).replace(',', ' ').split()]
            rows.append((m.group(1), m.group(2).lower(), {r.game_id: v for r, v in zip(REGIONS, vals)}))
    return rows


def read_previous():
    # a release added to the recipe since the file was written has no column yet: 0
    return {name: [cols.get(r.game_id, 0) for r in REGIONS] for name, _, cols in load_inc()}


def all_addr_names():
    """Every name in every game's game_addrs.txt, in recipes/runtime_names.txt and in the SDK
    masters (recipes/sdk_masters/*.txt) (the runtime's GA enum is their union, CMakeLists.txt;
    runtime_names.txt holds names only local recipes have; the masters the SDK names a recipe
    leaves to the build's own search)."""
    import glob
    names = []
    files = [os.path.join(recipe_dir(g), 'game_addrs.txt') for g in all_games()]
    files.append(os.path.join(ROOT, 'recipes', 'runtime_names.txt'))
    files += sorted(glob.glob(os.path.join(ROOT, 'recipes', 'sdk_masters', '*.txt')))
    for path in files:
        for ln in open(path, encoding='utf-8'):
            ln = ln.split('#', 1)[0].split()
            if ln and not ln[0].startswith('@'):   # (a master's "@build"/"@from" lines)
                names.append(ln[0])
    return names


# ---------------------------------------------------------------- the build's own SDK search
# A recipe names the SDK functions the runtime replaces for the releases whose files were here
# when its game_addrs.inc was made; another release's column (a PAL disc of a game written down
# from its US one, made on a player's PC) can be 0 for a name, and a name added to the runtime
# later (WPADControlLed, the old SDK's WPADSetAutoSamplingBuf) isn't in an older recipe at all.
# Then the game's own function ran on the controller state the runtime never sets up (it
# replaces WPADInit): Angry Birds Trilogy waited for an LED callback forever. So every build
# also looks for them in the disc it builds (tools/sdk_find.py, what it is sure of only) and
# fills in what the release's column lacks. What the recipe says always wins.

# raised when the fill's rules change (its cache is made again); sdk_find.VERSION counts too
FILL_VERSION = 2   # 2: evidence of its own, not agreeing hints only
_FILL_SHOWN = set()   # the releases whose fill was printed (release_addrs)


def finder_fill(r, column):
    """{name: address}: the SDK functions (and OSExceptionTable) tools/sdk_find.py finds for sure
    in release r's DOL ("active", what it would write as an address, and with evidence of its own:
    a signature, the same code, a confirmed position or an anchor) that r's column (column:
    {name: address}) has as 0 or doesn't list, on a function no other name of the column has,
    with a name the program knows (all_addr_names). {} without r's DOL and analysis. Saved in
    out/<id>/sdk_fill.json with the DOL's SHA-1, sdk_find's and the fill's versions and the
    references' stamp (sdk_find.references_stamp)."""
    import hashlib
    import json
    if not r.data_dir():
        return {}
    dol, funcs = r.dol(), r.out('functions.json')
    if not os.path.exists(dol) or not os.path.exists(funcs):
        return {}
    import sdk_find
    # (the references' stamp too: a changed SDK master or reference pack finds again)
    key = (f'{hashlib.sha1(open(dol, "rb").read()).hexdigest()}:sdk{sdk_find.VERSION}:fill{FILL_VERSION}'
           f':refs{sdk_find.references_stamp()}')
    cache = r.out('sdk_fill.json')
    found = None
    if os.path.exists(cache):
        saved = json.load(open(cache))
        if saved.get('key') == key:
            found = {k: int(v, 16) for k, v in saved['found'].items()}
    if found is None:
        print(f'{r.game_id}: looking for the SDK functions in its own code (tools/sdk_find.py)', flush=True)
        tgt = sdk_find.Game(r.game_id, dol, funcs)
        rows = sdk_find.find_all(tgt, sdk_find.load_references(), CONFIG.get('console', 'gc'), with_strength=True)
        # (sure, and with evidence of its own: agreeing position hints alone don't replace a
        # game function a recipe left out on purpose)
        found = {name: addr for name, _, addr, _, active, strong in rows if addr and active and strong}
        os.makedirs(os.path.dirname(cache), exist_ok=True)
        with open(cache, 'w') as fp:
            json.dump({'key': key, 'found': {k: f'{v:08X}' for k, v in found.items()}}, fp, indent=1)
    known = set(all_addr_names())
    taken = {a for a in column.values() if a}
    return {name: a for name, a in found.items()
            if not column.get(name) and a not in taken and name in known}


def release_addrs(r, native=False):
    """[(name, kind, address)] of release r for the recompiler: its game_addrs.inc column, with
    what the build's own SDK search finds that the column lacks (finder_fill) filled in, a name
    the recipe doesn't list added after its names. 0: a name this release doesn't have.
    native: also the ready native layers' functions (out/<id>/native_names.json), for binding
    overrides and hooks by name; without it, only those the program knows by name (its address
    table and recompiled originals)."""
    rows = [(name, kind, cols.get(r.game_id, 0)) for name, kind, cols in load_inc()]
    fill = finder_fill(r, {name: a for name, _, a in rows})
    if fill and r.game_id not in _FILL_SHOWN:   # (once per release, however often it is asked)
        _FILL_SHOWN.add(r.game_id)
        print(f'{r.game_id}: filled in from its own code: ' + ', '.join(f'{n} {a:08X}' for n, a in sorted(fill.items())))
    listed = {name for name, *_ in rows}
    rows = [(name, kind, a or fill.get(name, 0)) for name, kind, a in rows]
    rows += [(name, 'data' if name == 'OSExceptionTable' else 'func', a) for name, a in sorted(fill.items())
             if name not in listed]
    # the functions of the SDK libraries that can be native in this release (tools/build_generated.py
    # native_layers_for: out/<id>/native_names.json), for a native layer's overrides; a name the
    # recipe or the search already has keeps that address
    nn = r.out('native_names.json')
    if os.path.exists(nn):
        # binding: every one. The runtime's address table (and its recompiled originals,
        # PPC_ORIGINAL): only the names the program knows (all_addr_names, its GA enum), so the
        # runtime can find a native layer's game functions too (GameAddr: the AX resume callback,
        # audio/native_dsp.cpp), and a name it doesn't know never fails the address line-up
        # (runtime/region.cpp LineUpAddresses)
        have = {name for name, *_ in rows}
        known = None if native else set(all_addr_names())
        rows += [(name, 'func', a) for name, a in sorted(json.load(open(nn)).items())
                 if name not in have and (known is None or name in known)]
    return rows


def same_insn(m, a, b):
    return region_map.norm(m.a.read32(a)) == region_map.norm(m.b.read32(b))


def map_region(m, rows):
    out, errors = {}, []
    for name, kind, addr, _ in rows:
        if kind == 'func':
            t = m.map_func(addr)
            if t is None:
                errors.append(f'{name}: function {addr:08X} has no counterpart')
            elif addr not in m.exact:
                errors.append(f'{name}: function {addr:08X} -> {t:08X} has different code')
        elif kind == 'code':
            t = m.map_code(addr)
            if t is None or not same_insn(m, addr, t):
                errors.append(f'{name}: instruction {addr:08X} has no counterpart')
        else:
            t = m.map_data(addr)
            if t is None:
                errors.append(f'{name}: {addr:08X} is not in a data section')
        out[name] = t
    return out, errors


# (sdk_addrs.json's version: a new one makes every other program's list again; 2: same code as
# the disc's own main program, same_code_as_main)
EXEC_SDK_VERSION = 2


def same_code_as_main(tgt, rows, found):
    """{name: address} for the SDK functions the other program's search left open (not found
    for sure) that are the same code as in the disc's own main program, where the recipe has
    them: one function in the other program with exactly the same code (sdk_find's key: branch
    targets and addresses masked). The disc's programs are usually built with the same SDK, and
    the references may know a function only by position: Wii Sports + Wii Sports Resort's
    Wii Sports program had WPADControlDpd only as "one of two", the menu (main.dol) had it for
    sure, with the same code; left out, the real one ran on the WPAD state the HLE never makes,
    and the game crashed when its first remote connected."""
    import sdk_find
    if not REFERENCE.data_dir() or not os.path.exists(REFERENCE.out('functions.json')):
        return {}
    main = sdk_find.Game(REFERENCE.game_id, REFERENCE.dol(), REFERENCE.out('functions.json'))
    out = {}
    for name, kind, addr, _ in rows:
        if kind != 'func' or not addr or name in found or addr not in main.index:
            continue
        same = tgt.by_key.get(main.key(addr), [])
        if len(same) == 1:
            out[name] = same[0]
            print(f'{tgt.label}: {name} {same[0]:08X}, the same code as main.dol\'s {addr:08X}')
    return out


def exec_column(r, rows):
    """A release's other program (tools/regions.py Executable): the SDK functions and the
    exception table found in its DOL by tools/sdk_find.py (by comparing with the games that
    have a recipe), the rest 0. Saved in out/<id>/sdk_addrs.json with the DOL's SHA-1, so it
    is looked up once per DOL."""
    import hashlib
    import json
    import sdk_find
    dol = r.dol()
    # (with the references' stamp: a changed SDK master or reference pack finds again)
    sha = hashlib.sha1(open(dol, 'rb').read()).hexdigest() + ':refs' + sdk_find.references_stamp()
    cache = r.out('sdk_addrs.json')
    found = None
    if os.path.exists(cache):
        saved = json.load(open(cache))
        if saved.get('dol_sha1') == sha and saved.get('version') == EXEC_SDK_VERSION:
            found = {k: int(v, 16) for k, v in saved['addrs'].items()}
    if found is None:
        print(f'{r.game_id}: finding its SDK functions (tools/sdk_find.py)', flush=True)
        refs = sdk_find.load_references()
        tgt = sdk_find.Game(r.game_id, dol, r.out('functions.json'))
        rows_found = sdk_find.find_all(tgt, refs, CONFIG.get('console', 'gc'))
        # (only what it is sure of, or must have and found: "active" in its result)
        found = {name: addr for name, _, addr, _, active in rows_found if addr and active}
        found.update(same_code_as_main(tgt, rows, found))
        with open(cache, 'w') as fp:
            json.dump({'dol_sha1': sha, 'version': EXEC_SDK_VERSION,
                       'addrs': {k: f'{v:08X}' for k, v in found.items()}}, fp, indent=1)
    print(f'{r.game_id}: {sum(1 for n, *_ in rows if found.get(n))} of {len(rows)} addresses (SDK functions)')
    return {name: found.get(name, 0) for name, *_ in rows}


def pattern_column(r):
    """The routines tools/code_patterns.py finds by their code in a release's (or other
    program's) DOL, {name: address}; None when its DOL isn't here. Saved in
    out/<id>/code_patterns.json with the DOL's SHA-1."""
    import hashlib
    import json
    import code_patterns
    if not r.data_dir():
        return None
    dol = r.dol()
    if not os.path.exists(dol):
        return None
    data = open(dol, 'rb').read()
    # (the analysis' function starts, so a routine's address is a function the recompiler has)
    funcs_path = r.out('functions.json')
    funcs = json.load(open(funcs_path)) if os.path.exists(funcs_path) else None
    # (the detector's VERSION too, so a change to its patterns redoes the search)
    sha = hashlib.sha1(data).hexdigest() + f':{len(funcs) if funcs else 0}:v{code_patterns.VERSION}'
    cache = r.out('code_patterns.json')
    if os.path.exists(cache):
        saved = json.load(open(cache))
        if saved.get('dol_sha1') == sha:
            return {k: int(v, 16) for k, v in saved['addrs'].items()}
    found = code_patterns.find(data, funcs)
    os.makedirs(os.path.dirname(cache), exist_ok=True)
    with open(cache, 'w') as fp:
        json.dump({'dol_sha1': sha, 'addrs': {k: f'{v:08X}' for k, v in found.items()}}, fp, indent=1)
    return found


def main():
    rows = read_list()
    prev = read_previous()
    cols = {REFERENCE.game_id: {name: addr for name, _, addr, _ in rows}}
    errors = []
    for i, r in enumerate(REGIONS[1:], start=1):
        if isinstance(r, Executable):
            # another program on the disc: its SDK functions found by themselves; the game's
            # own addresses (patches, probes, game functions) are the menu's, 0 here
            if r.data_dir() and os.path.exists(r.out('functions.json')):
                cols[r.game_id] = exec_column(r, rows)
            else:
                cols[r.game_id] = {name: prev.get(name, [0] * len(REGIONS))[i] for name, *_ in rows}
            continue
        if r.data_dir() and REFERENCE.data_dir() and os.path.exists(r.out('functions.json')):
            print(f'{r.game_id}: mapping {len(rows)} addresses', flush=True)
            cols[r.game_id], err = map_region(region_map.load(r), rows)
            errors += [f'{r.game_id} {e}' for e in err]
        else:
            print(f'{r.game_id}: inputs not here, keeping the previous addresses')
            missing = [name for name, *_ in rows if name not in prev]
            if missing:
                errors.append(f'{r.game_id}: no previous address for {", ".join(missing)}')
            cols[r.game_id] = {name: prev.get(name, [0] * len(REGIONS))[i] for name, *_ in rows}
    if errors:
        sys.exit('\n'.join(errors))

    # the runtime's routines found by their code (setjmp/longjmp, a task switch it knows):
    # no recipe has to list them. A name the recipe lists keeps the recipe's address.
    found = {r.game_id: pattern_column(r) for r in REGIONS}
    listed = {name for name, *_ in rows}
    extra = sorted({n for f in found.values() if f for n in f} - listed)
    for name in extra:
        for i, r in enumerate(REGIONS):
            f = found[r.game_id]
            a = f.get(name, 0) if f is not None else prev.get(name, [0] * len(REGIONS))[i]
            # (a function the recipe already names under another name keeps that one only)
            cols[r.game_id][name] = 0 if a in {cols[r.game_id].get(n) for n in listed} else a
        rows.append((name, 'func', cols[REFERENCE.game_id][name], 'found by its code (tools/code_patterns.py)'))
    if extra:
        print(f'found by their code: {", ".join(extra)}')

    w = max((len(n) for n, *_ in rows), default=24)   # a game being added may have none yet
    lines = [
        f'// Generated by tools/game_addrs.py from {REL_DIR}/game_addrs.txt: the game addresses',
        '// the runtime and the recompiler use, one column per release. Do not edit.',
        '//',
        f'//        {"name,".ljust(w + 1)} kind, ' + ' '.join((r.game_id + ',').ljust(11) for r in REGIONS).rstrip(' ,'),
    ]
    for name, kind, _, desc in rows:
        vals = ', '.join(f'0x{cols[r.game_id][name]:08X}' for r in REGIONS)
        lines.append(f'GAME_ADDR({(name + ",").ljust(w + 1)} {KINDS[kind]}, {vals})' + (f'   // {desc}' if desc else ''))
    text = '\n'.join(lines) + '\n'
    old = open(OUT, newline='\n').read() if os.path.exists(OUT) else None
    if old != text:
        with open(OUT, 'w', newline='\n') as fp:
            fp.write(text)
        print(f'wrote {OUT}')
    else:
        print(f'{REL_DIR}/game_addrs.inc is up to date')


if __name__ == '__main__':
    main()
