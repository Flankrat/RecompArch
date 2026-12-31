# SPDX-License-Identifier: GPL-3.0-or-later
"""Builds game_addrs.inc for the selected game, with a column of addresses for each release.

  RECOMP_GAME=<game> python tools/game_addrs.py [--update-source]

The table goes into the build's generated folder (generated/<game>/game_addrs.inc), not the
recipe's folder; the recipe's committed copy is only what columns are carried over from until
the build has its own. --update-source (or RECOMP_ADDRS_IN_SOURCE=1) writes the recipe's copy
instead: for a maintainer who added a release and commits the result.

Every name in game_addrs.txt gets a row. That file gives the addresses of the reference
release, the first one listed in recipe.json; tools/region_map.py derives everyone else's from
each release's out/<ID>/functions.json. The script halts and lists the problems unless every
function pairs with one whose code is identical and every code address maps onto the same
instruction. When a release's disc or analysis is absent, its column is carried over from the
current .inc. After the listed names come the routines that tools/code_patterns.py locates by
their code. release_addrs, map_region, load_inc and read_list are the entry points other
modules call.
"""
import json
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))   # (tools/ importable)
import pool                                                # noqa: E402
import region_map                                          # noqa: E402
from regions import REFERENCE, REGIONS, ROOT, Executable   # noqa: E402
from game_config import CONFIG, GAME, game_file            # noqa: E402
from recipes import WORK, all_games, display_path, recipe_dir   # noqa: E402

SRC = game_file('game_addrs.txt')   # written-down addresses of the selected game
# The table of every release's addresses. A build writes it into the build's own generated
# folder (generated/<game>/, a hub game's build folder in a hub), never into the source tree: it
# used to rewrite recipes/<game>/game_addrs.inc in place, so a checkout changed under the program
# built from it, whose gen stamp hashes that folder (tools/code_stamp.py), and the program then
# asked for the library to be built again. The recipe's own game_addrs.inc stays as committed: it
# is where a column is read from until a build has made its own (SEED), and what a maintainer
# refreshes with --update-source (or RECOMP_ADDRS_IN_SOURCE=1) after adding a release.
SEED = game_file('game_addrs.inc')
OUT = os.path.join(WORK, 'generated', GAME, 'game_addrs.inc')
UPDATE_SOURCE = '--update-source' in sys.argv[1:] or os.environ.get('RECOMP_ADDRS_IN_SOURCE') == '1'
if UPDATE_SOURCE:
    OUT = SEED
REL_DIR = display_path(game_file()).replace(os.sep, '/')   # e.g. recipes/wii/blackknight
# the kinds of game_addrs.txt -> the kind argument of the GAME_ADDR macro
KINDS = {'func': 'FUNC', 'code': 'CODE', 'data': 'DATA'}


def name_of(parts):
    return parts[0]


def read_list():
    """game_addrs.txt's entries as [(name, kind, address, description)], in file order."""
    rows = []
    with open(SRC, encoding='utf-8') as fp:
        for line in fp:
            line = line.split('#', 1)[0].strip()   # (drop comments and blank lines)
            if not line:
                continue
            parts = line.split(None, 3)   # name, kind, address, then the description as is
            name = name_of(parts)
            if len(parts) < 3:
                sys.exit(f'{display_path(SRC)}: {name}: needs a kind and an address')
            if parts[2].startswith('?'):
                sys.exit(f'{display_path(SRC)}: {name}: its address is not known yet')
            addr = int(parts[2], 16)
            kind = parts[1]
            if kind not in KINDS:
                sys.exit(f'{display_path(SRC)}: {name}: unknown kind {kind!r} (expected {", ".join(KINDS)})')
            rows.append((name, kind, addr, parts[3] if len(parts) > 3 else ''))
    return rows


def load_inc():
    """The existing game_addrs.inc as [(name, kind, {game ID: address})], in file order;
    the recipe's committed one when this build hasn't written its own yet; [] when neither exists."""
    path = OUT if os.path.exists(OUT) else SEED
    if not os.path.exists(path):
        return []
    with open(path, encoding='utf-8') as fp:
        text = fp.read()
    ids = [r.game_id for r in REGIONS]
    out = []
    # GAME_ADDR(name, KIND, 0x..., 0x...): the values in REGIONS order
    for m in re.finditer(r'GAME_ADDR\((\w+),\s*(\w+)((?:,\s*0x[0-9A-F]+)+)\)', text):
        values = [int(v, 16) for v in re.findall(r'0x([0-9A-F]+)', m.group(3))]
        out.append((m.group(1), m.group(2).lower(), dict(zip(ids, values))))
    return out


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
        with open(path, encoding='utf-8') as fh:
            text = fh.read()
        for raw in text.split('\n'):
            fields = raw.partition('#')[0].split()
            # directive lines of a master ("@build", "@from") start with '@': not names
            if fields and fields[0][0] != '@':
                names.append(fields[0])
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
    """Whether a in the map's first DOL and b in its second hold the same instruction
    (addresses and branch targets masked)."""
    wa, wb = m.a.read32(a), m.b.read32(b)
    return wa is not None and wb is not None and region_map.norm(wa) == region_map.norm(wb)


def map_region(m, rows):
    """The rows' addresses in the release m maps to: ({name: address or None}, [problems])."""
    out, errors = {}, []
    for name, kind, addr, _ in rows:
        if kind == 'func':
            # its counterpart in this release: identical code is required
            b = m.map_func(addr)
            out[name] = b
            if b is None:
                errors.append(f'{name}: no matching function found for {addr:08X} in this release')
            elif addr not in m.exact:
                errors.append(f'{name}: function {addr:08X} pairs with {b:08X}, but the code is not the same')
        elif kind == 'code':
            # where this address lands in the release: it has to be an identical instruction
            b = m.map_code(addr)
            out[name] = b
            if b is None or not same_insn(m, addr, b):
                errors.append(f'{name}: no identical instruction found for {addr:08X} in this release')
        else:
            # data: moved with its section
            b = m.map_data(addr)
            out[name] = b
            if b is None:
                errors.append(f'{name}: {addr:08X} lies outside every data section, so it cannot be moved')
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
    """exec_search's addresses for every row, 0 for what it didn't find."""
    found = exec_search(r, rows)
    print(f'{r.game_id}: {sum(1 for n, *_ in rows if found.get(n))} of {len(rows)} addresses (SDK functions)')
    return {name: found.get(name, 0) for name, *_ in rows}


def exec_search(r, rows):
    """A release's other program (tools/regions.py Executable): the SDK functions and the
    exception table found in its DOL by tools/sdk_find.py (by comparing with the games that
    have a recipe): {name: address}. Saved in out/<id>/sdk_addrs.json with the DOL's SHA-1, so it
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
    return found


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
    with open(dol, 'rb') as fh:
        data = fh.read()
    # the analysis' function list: the found addresses must be functions the recompiler has
    funcs = None
    funcs_path = r.out('functions.json')
    if os.path.exists(funcs_path):
        with open(funcs_path) as fh:
            funcs = json.load(fh)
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


def search_program(game_id):
    """The searches main() asks for in one of the disc's programs, whose answers they keep in out/<id>/ (pool.each)."""
    r = next(r for r in REGIONS if r.game_id == game_id)
    if isinstance(r, Executable):
        exec_search(r, read_list())
    pattern_column(r)


def main():
    if any(a in ('-h', '--help') for a in sys.argv[1:]):
        print(__doc__)
        return
    rows = read_list()
    prev = read_previous()
    # one {name: address} per release, REGIONS order; the reference one is the file itself
    cols = [{name: addr for name, _, addr, _ in rows}]
    errors = []
    pool.each(search_program, [r.game_id for r in REGIONS if r.data_dir() and os.path.exists(r.out('functions.json'))])
    for i, r in enumerate(REGIONS[1:], 1):
        if isinstance(r, Executable):
            # another program on the disc: its SDK functions, found in its own code
            if r.data_dir() and os.path.exists(r.out('functions.json')):
                cols.append(exec_column(r, rows))
            else:
                cols.append({name: prev[name][i] if name in prev else 0 for name, *_ in rows})
        elif r.data_dir() and REFERENCE.data_dir() and os.path.exists(r.out('functions.json')):
            # another release: map every address from the reference release
            print(f'{r.game_id}: mapping {len(rows)} addresses from {REFERENCE.game_id}', flush=True)
            col, errs = map_region(region_map.load(r), rows)
            cols.append(col)
            errors += [f'{r.game_id} {e}' for e in errs]
        else:
            # inputs missing: keep what the existing file has
            print(f'{r.game_id}: disc or analysis not here, keeping its previous addresses')
            lost = [name for name, *_ in rows if name not in prev]
            if lost:
                errors.append(f'{r.game_id}: the existing .inc has no address to keep for {", ".join(lost)}')
            cols.append({name: prev[name][i] if name in prev else 0 for name, *_ in rows})
    if errors:
        sys.exit('\n'.join(errors))

    # routines found by their code (tools/code_patterns.py), after the listed names
    found = [pattern_column(r) for r in REGIONS]
    listed = {name for name, *_ in rows}
    extra = sorted({n for f in found if f is not None for n in f} - listed)
    taken = [{c[name] for name in listed} for c in cols]   # each release's listed addresses
    for name in extra:
        for i, f in enumerate(found):
            if f is not None:
                v = f.get(name, 0)
            else:
                v = prev[name][i] if name in prev else 0
            cols[i][name] = 0 if v in taken[i] else v   # (an address a listed name has: not this)
        rows.append((name, 'func', cols[0][name], 'found by its code with tools/code_patterns.py'))
    if extra:
        print('found by their code: ' + ', '.join(extra))

    # the .inc: comment header, then one GAME_ADDR line per row
    w = max((len(name) for name, *_ in rows), default=24)
    ids = [r.game_id for r in REGIONS]
    lines = [f'// Made by tools/game_addrs.py from {REL_DIR}/game_addrs.txt; do not edit by hand.',
             '// One GAME_ADDR line per game address, one address column per release:',
             '//',
             '//        ' + 'name,'.ljust(w + 1) + ' kind, '
             + ''.join((x + ',').ljust(12) for x in ids[:-1]) + ids[-1]]   # (IDs over their columns)
    for row in rows:
        name, kind, _address, desc = row
        values = ', '.join(f'0x{c[name]:08X}' for c in cols)
        line = f'GAME_ADDR({(name + ",").ljust(w + 1)} {KINDS[kind]}, {values})'
        if desc:
            line += f'   // {desc}'
        lines.append(line)
    text = '\n'.join(lines) + '\n'

    # written only when it changed (so the build doesn't redo what depends on it)
    old = None
    if os.path.exists(OUT):
        with open(OUT, encoding='utf-8', newline='') as fp:
            old = fp.read()
    if old != text:
        os.makedirs(os.path.dirname(OUT), exist_ok=True)
        with open(OUT, 'w', encoding='utf-8', newline='') as fp:
            fp.write(text)
        print(f'wrote {display_path(OUT)}')
    else:
        print(f'{display_path(OUT)} is up to date')


if __name__ == '__main__':
    main()
