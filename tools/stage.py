# SPDX-License-Identifier: GPL-3.0-or-later
"""Stages each release's main.dol for recompiling: out/<id>/staging/main.dol.

  RECOMP_GAME=<game> python tools/stage.py [--gecko <game ID>=<file> ...]
      stages every installed release of the game and prints what the patches did
  python tools/stage.py --help

The installed game data (game/<id>/, written by recomparch_install) is the read-only base:
nothing here changes it, and the runtime keeps reading the game's files from it. The
recompiler reads the staged copy instead (tools/regions.py Region.dol()), which is the base
main.dol with the enabled patches applied. tools/build_generated.py runs this first.

Code mods (--mod <folder>, repeatable, in load order; tools/code_mods.py says what counts)
come first: a mod's replacement main.dol (the first one in load order), then the mods'
patches for it (tools/patches.py; a BPS/UPS patch that isn't for this release's main.dol is
skipped). Their C++ hooks are listed for tools/recomp.py. The program applies the staged
main.dol's changes when it loads main.dol (tools/recomp.py writes them into the generated
code). The code modules the mods replace or patch are linked and listed as "mod_modules"
(recompiled next to the originals: mod_modules(), Region.modules()).

Gecko codes, in this order (see tools/gecko.py for what happens to each code):
  1. the release's Gecko code files from recipe.json, "gecko": {"<game ID>": [file, ...]}
     (paths relative to the recipe folder)
  2. --gecko <game ID>=<file> arguments (any path; repeatable)
  3. the code mods' Gecko files
  4. the game options' codes (recipe.json "options": a JSON file naming each option's codes;
     load_options): compiled both ways and switched while playing, never baked
     (docs/adding-a-game.md "Game options"); staged.json "options", "switched", "restores"
Only codes that write the game's code (.text) are baked in; inserted assembly (C2) is listed
in out/<id>/staging/staged.json ("inserted") for tools/recomp.py to recompile into the
function it hooks; the others are listed there too ("runtime", "unsupported") and printed
as warnings.

staged.json also records the SHA-1 of the base and the staged main.dol; build_generated.py
reanalyses a release when the staged main.dol changed since its functions.json was made.
Files are only rewritten when their content changes.
"""
import json
import os
import re
import struct
import sys

if __name__ == '__main__' and ('-h' in sys.argv or '--help' in sys.argv):
    print(__doc__)                             # before game_config, which needs RECOMP_GAME
    sys.exit(0)
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import code_mods                               # noqa: E402
import gecko                                   # noqa: E402
import patches                                 # noqa: E402
from dol import Dol                            # noqa: E402
from game_config import CONFIG, game_file      # noqa: E402
from regions import REGIONS                    # noqa: E402


def gecko_args(argv):
    """{game ID: [file, ...]} from --gecko ID=FILE arguments."""
    found = {}
    for i, a in enumerate(argv):
        if a == '--gecko' and i + 1 < len(argv):
            gid, sep, path = argv[i + 1].partition('=')
            if not sep or not path:
                sys.exit(f'--gecko {argv[i + 1]}: expected <game ID>=<file>')
            found.setdefault(gid.upper(), []).append(os.path.abspath(path))
    return found


def gecko_files(region, argv):
    """The release's Gecko code files: recipe.json first, then --gecko arguments."""
    files = [game_file(*f.split('/')) for f in CONFIG.get('gecko', {}).get(region.game_id, [])]
    files += gecko_args(argv).get(region.game_id, [])
    for f in files:
        if not os.path.exists(f):
            sys.exit(f'{region.game_id}: Gecko code file {f} does not exist')
    return files


def load_options(region):
    """The game's options (recipe.json "options": a JSON file in the recipe folder) for this
    release: ([option entries for staged.json], [their Gecko codes, each marked with its
    option's index], [presets: the versions the launcher offers, with option indices]).
    An option is a set of Gecko codes the player switches while playing (see the module
    doc); its codes come from the files under "codes" for this game ID."""
    spec = CONFIG.get('options')
    if not spec:
        return [], [], []
    path = game_file(*spec.split('/'))
    with open(path, encoding='utf-8') as fp:
        data = json.load(fp)
    folder = os.path.dirname(path)
    files = [os.path.join(folder, *f.split('/')) for f in data.get('codes', {}).get(region.game_id, [])]
    if not files:
        return [], [], []
    by_name = {}
    for f in files:
        for c in gecko.load(f):
            by_name[c.name] = c
    entries, codes, used = [], [], set()
    for idx, opt in enumerate(data['options']):
        mine = []
        for n in opt['codes']:
            if n not in by_name:
                sys.exit(f'{spec}: option {opt["id"]}: no code named {n!r} in {", ".join(files)}')
            c = by_name[n]
            c.option = idx
            mine.append(c)
            used.add(n)
        codes += mine
        # the codes as text for the program's code engine (runtime/gecko/gecko.cpp), which
        # runs an option's data writes every frame while it is on
        text = ''.join(f'${c.name}\n' + ''.join(f'{h:08X} {lo:08X}\n' for h, lo in c.lines) for c in mine)
        entries.append({k: opt.get(k, '') for k in ('id', 'name', 'group', 'about', 'credit')}
                       | {'default': bool(opt.get('default')), 'setting': opt.get('setting', ''), 'codes': text})
    for n in by_name:
        if n not in used:
            print(f'{region.game_id}: note: {spec}: the code {n!r} is in no option (not used)')
    # presets: the versions the launcher offers, each a set of options (by index) turned on
    index = {opt['id']: i for i, opt in enumerate(data['options'])}
    for p in data.get('presets', []):
        bad = [o for o in p.get('options', []) if o not in index]
        if bad:
            sys.exit(f'{spec}: preset {p["id"]}: no option {", ".join(bad)}')
    presets = [{'id': p['id'], 'name': p['name'], 'about': p.get('about', ''),
                'options': [index[o] for o in p.get('options', [])]} for p in data.get('presets', [])]
    return entries, codes, presets


def _write_if_changed(path, data):
    """Writes data (bytes) unless the file already holds exactly that."""
    if os.path.exists(path):
        with open(path, 'rb') as fp:
            if fp.read() == data:
                return
    with open(path, 'wb') as fp:
        fp.write(data)


def mod_args(argv):
    """The code mods given with --mod <folder> (repeatable), in load order."""
    mods = []
    for i, a in enumerate(argv):
        if a == '--mod' and i + 1 < len(argv):
            if not os.path.isdir(argv[i + 1]):
                sys.exit(f'--mod {argv[i + 1]}: not a folder')
            mods.append(code_mods.CodeMod(argv[i + 1]))
    return mods


def apply_mods(region, mods, base):
    """main.dol with the mods' replacement and patches applied, in load order, and a report
    per mod: {name, fingerprint, applied: [...], skipped: [...]}."""
    dol, reports = base, []
    replaced_by = None
    for m in mods:
        rep = {'name': m.name, 'fingerprint': m.fingerprint(), 'for_release': m.for_release(region.game_id),
               'applied': [], 'skipped': []}
        reports.append(rep)
        if not m.for_release(region.game_id):
            rep['skipped'].append(f'made for {", ".join(m.releases)}, not {region.game_id}')
            continue
        if m.dol:
            if replaced_by:
                rep['skipped'].append(f'its main.dol: {replaced_by} comes first in the load order and replaces it too')
            else:
                with open(m.dol, 'rb') as fp:
                    dol = fp.read()
                replaced_by = m.name
                rep['applied'].append('replaces main.dol')
        for p in m.patches:
            name = os.path.relpath(p, m.dir).replace(os.sep, '/')
            with open(p, 'rb') as fp:
                data = fp.read()
            try:
                dol = patches.apply(p, data, dol)
                rep['applied'].append(f'patch {name}')
            except patches.PatchError as e:
                # a mod may bring one patch per release: the others don't fit this main.dol
                rep['skipped'].append(f'patch {name}: {e}')
        for p, why in m.unsupported:
            rep['skipped'].append(f'{os.path.relpath(p, m.dir)}: {why}')
    return dol, reports


def _mod_file(m, disc_path):
    """A mod's replacement for a disc file (relative to files/) and its patches for it:
    (replacement path or None, [patch paths]). Looked up the way the program does
    (runtime/mods/mods.cpp): case-insensitive, at the top or under files/; patches named
    <file>.<ext> there or under patches/."""
    want = disc_path.lower()
    repl, found = None, []
    for root, _, names in os.walk(m.dir):
        rel_root = os.path.relpath(root, m.dir).replace(os.sep, '/')
        for n in sorted(names):
            rel = n if rel_root == '.' else f'{rel_root}/{n}'
            low = rel.lower()
            for prefix in ('files/', ''):
                if low.startswith(prefix) and low[len(prefix):] == want:
                    repl = repl or os.path.join(root, n)
            target = patches.target_name(low)
            if target is not None:
                for prefix in ('files/', 'patches/', 'files/patches/', ''):
                    if target.startswith(prefix) and target[len(prefix):] == want:
                        found.append(os.path.join(root, n))
                        break
    return repl, sorted(found)


def modded_file(mods, game_id, disc_path, original):
    """A disc file as the enabled mods make it at run time: the first replacement in load
    order, then every mod's patches for it in load order. (bytes, [what happened])."""
    data, notes, replaced = original, [], False
    for m in mods:
        if not m.for_release(game_id):
            continue
        repl, plist = _mod_file(m, disc_path)
        if repl and not replaced:
            with open(repl, 'rb') as fp:
                data = fp.read()
            replaced = True
            notes.append(f'{m.name} replaces it')
        for p in plist:
            with open(p, 'rb') as fp:
                patch = fp.read()
            try:
                data = patches.apply(p, patch, data)
                notes.append(f'{m.name}: {os.path.basename(p)}')
            except patches.PatchError as e:
                notes.append(f'{m.name}: {os.path.basename(p)} not applied: {e}')
    return data, notes


def mod_modules(region, mods):
    """The code modules the mods change (tools/modules.py): for each recipe module entry
    whose file a mod replaces or patches (or the archive holding it, "x.cvm:name"), an entry
    for the modded module, linked at the same place, written to out/<id>/staging/modules/.
    The program tells the original and the modded one apart by the code in memory, so both
    stay recompiled. Returns ([entries], [report lines])."""
    import cvm
    import lz
    from rso import fnv1a64
    import modules as modules_tool
    specs = list(region.recipe_modules())
    if region.module():
        specs.append(dict(region.module(), name=region.module().get('name', 'module')))
    out, lines = [], []
    for spec in specs:
        path, _, inner = spec['file'].partition(':')
        if not path.lower().startswith('files/'):
            continue
        disc_path = path[len('files/'):]
        full = os.path.join(region.data_dir(), *path.split('/'))
        if not os.path.exists(full):
            continue
        with open(full, 'rb') as fp:
            original = fp.read()
        data, notes = modded_file(mods, region.game_id, disc_path, original)
        if data == original:
            continue
        try:
            raw = cvm.read_bytes(data, inner) if inner else data
            if spec.get('compression') == 'lz10':
                raw = lz.decompress(raw)
            linked = modules_tool.link_spec(region, dict(spec, path=None, raw=raw))
        except Exception as e:   # noqa: BLE001  (a mod's file that isn't a module we can link)
            lines.append(f'module {spec["name"]} ({"; ".join(notes)}): cannot link the modded file: {e}')
            continue
        _, _, img = linked.code_range()
        if f'{fnv1a64(img):016x}' == spec['code_hash'].lower():
            # only its data changed: the recompiled original runs it (data is read from memory)
            lines.append(f'module {spec["name"]}: modded ({"; ".join(notes)}), same code: nothing to recompile')
            continue
        who = '+'.join(m.name for m in mods if m.for_release(region.game_id) and any(n.startswith(m.name) for n in notes))
        slug = ''.join(c if c.isalnum() else '_' for c in who)[:40] or 'mod'
        name = f'{spec["name"]}~{slug}'
        dest = region.out('staging', 'modules', name + '.bin')
        os.makedirs(os.path.dirname(dest), exist_ok=True)
        _write_if_changed(dest, raw)
        entry = {k: v for k, v in spec.items() if k in ('base', 'bss', 'stubs')}
        entry.update({'name': name, 'file': spec['file'], 'path': dest, 'variant_of': spec['name'],
                      'code_hash': f'{fnv1a64(img):016x}'})
        out.append(entry)
        lines.append(f'module {spec["name"]}: modded ({"; ".join(notes)}), recompiled as {name}')
    return out, lines


def module_places(region):
    """The code modules where Gecko code lists expect them (recipe "module_addresses":
    {module name: its code's address in the game's usual memory layout}), as
    gecko.ModulePlace for codes that write into or insert assembly into them."""
    want = CONFIG.get('module_addresses') or {}
    if not want or not region.data_dir():
        return []
    import rel_modules
    out = []
    files = rel_modules.wanted_files(region)
    for path, name in zip(files, rel_modules.module_names(files)):
        if name not in want:
            continue
        # (a .rso too: link_any; its imports are placeholders here, as they are masked anyway)
        try:
            linked = rel_modules.link_any(path, rel_modules.read_file(region.data_dir(), path))[0]
            begin, _, img = linked.code_range()
        except rel_modules.READ_ERRORS:
            continue   # (damaged: tools/rel_modules.py says so)
        out.append(gecko.ModulePlace(name, int(want[name], 16), begin, img))
    return out


def _add_data_section(dol_bytes, addr, data):
    """main.dol with one more data section (an unused one of the 11) loading data at addr."""
    out = bytearray(dol_bytes)
    for i in range(7, 18):
        if struct.unpack_from('>I', out, 0x90 + 4 * i)[0] == 0:
            break
    else:
        raise ValueError('main.dol has no unused data section left')
    out += b'\0' * (-len(out) % 32)
    struct.pack_into('>I', out, 4 * i, len(out))
    struct.pack_into('>I', out, 0x48 + 4 * i, addr)
    struct.pack_into('>I', out, 0x90 + 4 * i, len(data) + (-len(data) % 32))
    out += data + b'\0' * (-len(data) % 32)
    return bytes(out)


def launcher_codes(region, dol_bytes):
    """What a mod's launcher does before the game starts (recipe release "launcher"; Project+'s
    SD card launcher), done to the staged main.dol instead: the patches of its settings file
    (gc.txt: poke(addr, value), pokeifequal(addr, value, addr2, value2)), and its code list
    loaded at the settings' codeliststart, plus lists the game itself reads into memory while
    it runs (extra_lists, at their address). The lists go into main.dol as data sections, so
    they are in memory from the start where their codes expect them (inserted assembly runs
    from there; codes use their own lines' addresses). Returns (main.dol bytes,
    [(header address, [Code], .gct bytes)])."""
    spec = region.launcher
    root = region.data_dir()
    settings = open(os.path.join(root, *spec['settings'].split('/')), encoding='utf-8', errors='replace').read()
    dol = bytearray(dol_bytes)
    d = Dol(bytes(dol))

    def offset(addr):
        for s in d.sections:
            if s.addr <= addr < s.addr + s.size:
                return s.offset + addr - s.addr
        return None

    start = None
    for ln in settings.splitlines():
        ln = ln.split('#', 1)[0].strip().replace(' ', '')
        m = re.match(r'codeliststart=([0-9A-Fa-f]+)', ln)
        if m:
            start = int(m.group(1), 16)
        m = re.match(r'poke\(([0-9A-Fa-f]+),([0-9A-Fa-f]+)\)', ln)
        if m and offset(int(m.group(1), 16)) is not None:
            struct.pack_into('>I', dol, offset(int(m.group(1), 16)), int(m.group(2), 16))
        m = re.match(r'pokeifequal\(([0-9A-Fa-f]+),([0-9A-Fa-f]+),([0-9A-Fa-f]+),([0-9A-Fa-f]+)\)', ln)
        if m:
            a, want, a2, val = (int(g, 16) for g in m.groups())
            o, o2 = offset(a), offset(a2)
            if o is not None and o2 is not None and struct.unpack_from('>I', dol, o)[0] == want:
                struct.pack_into('>I', dol, o2, val)
    if start is None:
        raise ValueError(f'{spec["settings"]}: no codeliststart')
    lists = [(start, spec['codes'])] + [(int(e['address'], 16), e['file']) for e in spec.get('extra_lists', [])]
    # words the launcher leaves in memory for the codes (recipe "memory": {address: value};
    # Project+'s codes read 805664EC, just before its list, as "the SD card is mounted"). They
    # go into the list's data section, which starts that much earlier (main.dol has few free
    # data sections)
    memory = {int(a, 16): int(v, 16) for a, v in (spec.get('memory') or {}).items()}
    out = bytes(dol)
    found = []
    for k, (addr, rel) in enumerate(lists):
        gct = open(os.path.join(root, *rel.split('/')), 'rb').read()
        codes = gecko.parse_gct(gct, os.path.basename(rel))
        for c in codes:
            c.gct_addr = addr
        mine = {a: v for a, v in memory.items() if addr - 0x1000 <= a < addr} if k == 0 else {}
        first = min(mine, default=addr) & ~3
        pre = bytearray(addr - first)
        for a, v in mine.items():
            struct.pack_into('>I', pre, a - first, v)
        out = _add_data_section(out, first, bytes(pre) + gct)
        found.append((addr, codes, gct))
    return out, found


DOLPHIN_PATCHES = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'data', 'dolphin_patches.json')


def dolphin_codes(game_id, dol):
    """Dolphin's default-on patches for this game (tools/data/dolphin_patches.json, made by
    tools/dolphin_flags.py), as Gecko writes, and notes on the ones left out.

    Dolphin keeps per-game memory patches it turns on by default: fixes for the game itself
    (The Hulk runs uncapped without its frame-rate limiter, NFS Hot Pursuit 2 the same).
    Files are layered like Dolphin's (first letter, first three characters, whole ID). A
    write with a compare value happens only when memory holds that value: checked here
    against main.dol, and left out when the address isn't in main.dol (a code module's code,
    which this can't see before the game runs)."""
    try:
        with open(DOLPHIN_PATCHES, encoding='utf-8') as f:
            table = json.load(f)['patches']
    except (OSError, ValueError, KeyError):
        return [], []
    codes, notes = [], []
    for stem in (game_id[:1], game_id[:3], game_id):
        for p in table.get(stem, []):
            lines = []
            for addr, size, value, compare in p['writes']:
                if not 0x80000000 <= addr < 0x82000000:
                    notes.append(f'{p["name"]}: {addr:08X} is outside the first 32 MiB, left out')
                    continue
                if compare is not None:
                    s = dol.section_at(addr)
                    have = int.from_bytes(s.data[addr - s.addr:addr - s.addr + size], 'big') if s else None
                    if have != compare:
                        notes.append(f'{p["name"]}: {addr:08X} holds '
                                     f'{"nothing in main.dol" if have is None else f"{have:X}"}, not {compare:X}: left out')
                        continue
                kind = {1: 0x00000000, 2: 0x02000000, 4: 0x04000000}[size]
                lines.append((kind | (addr & 0x01FFFFFF), value & ((1 << (8 * size)) - 1)))
            if lines:
                codes.append(gecko.Code(f'Dolphin: {p["name"]}', lines, f'Dolphin GameSettings {stem}.ini'))
    return codes, notes


DOLPHIN_OPTIONS = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'data', 'dolphin_options.json')


def dolphin_options(region, dol, first_index):
    """The codes Dolphin's game settings offer for this game but leave off (16:9 widescreen,
    60 FPS, ...; tools/data/dolphin_options.json, made by tools/dolphin_flags.py), as game
    options any game gets without a recipe of its own: ([option entries], [their codes]).
    Files are layered like Dolphin's (first letter, first three characters, whole ID; a file
    for one revision, "<ID>r<n>", is left out: its addresses can be another revision's). A
    patch write with a compare value is kept only when main.dol holds that value; an option
    with a code the code engine can't run (gecko.classify: unsupported) is left out. Off by
    default, as in Dolphin; the player switches them in Settings > Game options."""
    try:
        with open(DOLPHIN_OPTIONS, encoding='utf-8') as f:
            table = json.load(f)['options']
    except (OSError, ValueError, KeyError):
        return [], []
    gid = region.game_id
    entries, codes, seen = [], [], set()
    for stem in (gid[:1], gid[:3], gid):
        for o in table.get(stem, []):
            if o['name'] in seen or 'netplay' in o['name'].lower():
                continue   # (a netplay setup code is for Dolphin's netplay, not a player's option)
            seen.add(o['name'])
            if o['kind'] == 'patch':
                lines = []
                for addr, size, value, compare in o['writes']:
                    if not 0x80000000 <= addr < 0x82000000:
                        lines = []
                        break
                    if compare is not None:
                        sec = dol.section_at(addr)
                        have = int.from_bytes(sec.data[addr - sec.addr:addr - sec.addr + size], 'big') if sec else None
                        if have != compare:
                            lines = []   # (another revision's patch: not this game's code)
                            break
                    kind = {1: 0x00000000, 2: 0x02000000, 4: 0x04000000}[size]
                    lines.append((kind | (addr & 0x01FFFFFF), value & ((1 << (8 * size)) - 1)))
            else:
                lines = [tuple(x) for x in o['lines']]
            if not lines:
                continue
            code = gecko.Code(f'Dolphin: {o["name"]}', lines, f'Dolphin GameSettings {stem}.ini')
            check = gecko.classify([code], dol, module_places(region))
            if check.unsupported:
                print(f'{gid}: note: Dolphin option {o["name"]!r} left out: {check.unsupported[0][1]}')
                continue
            if any(i[3] == 'hook' for i in check.inserted):
                # (assembly inside the code's own if-block: only the code engine can switch it,
                # with the code file next to the program, not a game option)
                print(f'{gid}: note: Dolphin option {o["name"]!r} left out: assembly inside an if-block')
                continue
            code.option = first_index + len(entries)
            low = o['name'].lower()
            group = ('Display' if 'widescreen' in low or '16:9' in low else
                     'Frame rate' if 'fps' in low or 'frame' in low else 'From Dolphin')
            slug = re.sub(r'[^a-z0-9]+', '_', low).strip('_')[:40]
            while any(e['id'] == f'dolphin_{slug}' for e in entries):
                slug += '_2'   # (two codes whose names start the same)
            text = f'${code.name}\n' + ''.join(f'{h:08X} {lo:08X}\n' for h, lo in code.lines)
            entries.append({'id': f'dolphin_{slug}', 'name': o['name'], 'group': group,
                            'about': "A code Dolphin's game settings offer for this game (off there too).",
                            'credit': 'Dolphin GameSettings', 'default': False, 'setting': '', 'codes': text})
            codes.append(code)
    return entries, codes


def stage(region, argv):
    """Writes out/<id>/staging/main.dol (+ staged.json) for one release; returns staged.json's content."""
    base_path = region.base_dol()
    with open(base_path, 'rb') as fp:
        base = fp.read()
    mods = mod_args(argv)
    modded, mod_reports = apply_mods(region, mods, base)
    files = gecko_files(region, argv)
    for m in mods:
        if m.for_release(region.game_id):
            files += m.gecko_for(region.game_id)
    codes = [c for f in files for c in gecko.load(f)]
    # Dolphin's default-on patches for the game go first (the recipe's own codes can then
    # change the same places); recipe.json "dolphin_patches": false turns them off
    dolphin, dolphin_notes = ([], []) if CONFIG.get('dolphin_patches') is False \
        else dolphin_codes(region.game_id, Dol(modded))
    codes = dolphin + codes
    # a code list built into the disc's main.dol (a Gecko-patched disc):
    # its handler is unhooked and the list goes first, as the disc's own codes
    embedded = gecko.find_embedded(modded)
    if embedded:
        modded = gecko.unhook(modded, embedded['hooks'])
        codes = embedded['codes'] + codes
    # a mod's launcher (Project+): its patches and code lists, where it would put them
    lists = []
    if region.launcher:
        modded, lists = launcher_codes(region, modded)
        codes = [c for _, cs, _ in lists for c in cs] + codes
    # the game's options: their codes go last, after a full terminator (E0, base address
    # 80000000), so an if-block or base address left open by the codes above can't reach them
    options, option_codes, presets = load_options(region)
    # and Dolphin's optional codes for it (widescreen, 60 FPS...): any game gets these
    d_entries, d_codes = dolphin_options(region, Dol(modded), len(options))
    options, option_codes = options + d_entries, option_codes + d_codes
    if option_codes:
        codes += [gecko.Code('(end of the code files)', [(0xE0000000, 0x80008000)])] + option_codes
    res = gecko.classify(codes, Dol(modded), module_places(region)) if codes else gecko.Result()
    staged = gecko.apply(modded, Dol(modded), res.baked) if res.baked else modded

    os.makedirs(region.out('staging'), exist_ok=True)
    _write_if_changed(region.out('staging', 'main.dol'), staged)
    try:
        base_rel = os.path.relpath(base_path, region.out('staging'))
    except ValueError:   # (Windows: the install on another drive than the build folder)
        base_rel = os.path.abspath(base_path)
    info = {
        'base': base_rel.replace(os.sep, '/'),
        'base_sha1': gecko.sha1(base),
        'staged_sha1': gecko.sha1(staged),
        'gecko_files': files,
        # Dolphin's default-on patches used (dolphin_codes) and the ones left out, with why
        'dolphin_patches': [c.name for c in dolphin],
        'dolphin_patches_left_out': dolphin_notes,
        **res.to_json(),
        # the game's options (load_options), in order: the index is the option's number in
        # the generated code ("option" in "inserted", "switched" and "restores")
        'options': options,
        # the versions the launcher offers (options.json "presets"): option indices turned on
        'presets': presets,
        # code mods: what each did here, and their C++ hooks (tools/recomp.py compiles them in)
        'mods': mod_reports,
        'hooks': [{'mod': m.name, 'file': p} for m in mods if m.for_release(region.game_id) for p in m.hooks],
        # the disc's own code list (find_embedded): what was undone, and the list (.gct bytes)
        # for the program's code engine, which runs its data writes and ifs every frame (its
        # writes into code are compiled in: the engine skips those)
        'embedded_gecko': ({'gct_addr': f'{embedded["gct_addr"]:08X}', 'lines': len(embedded['codes'][0].lines),
                            'unhooked': [f'{a:08X}' for a, _, _ in embedded['hooks']]} if embedded else None),
        'builtin_gct': ((gecko.GCT_MAGIC + b''.join(struct.pack('>II', h, l) for h, l in embedded['codes'][0].lines)
                         + struct.pack('>II', 0xF0000000, 0)).hex().upper() if embedded else ''),
        # a launcher's code lists (launcher_codes): each where it is in memory, run by the
        # program's code engine like the disc's own list
        'builtin_lists': [{'addr': f'{a:08X}', 'gct': g.hex().upper()} for a, _, g in lists],
    }
    # the code modules the mods change: recompiled next to the originals (tools/modules.py,
    # Region.modules())
    info['mod_modules'], info['module_report'] = mod_modules(region, mods)
    _write_if_changed(region.out('staging', 'staged.json'), json.dumps(info, indent=1).encode() + b'\n')
    return info


def report(region, info):
    """Prints one line per release, plus a warning per code that wasn't baked."""
    n = len(info['baked'])
    patched = 'unchanged copy of the install' if info['staged_sha1'] == info['base_sha1'] else f'{n} baked writes'
    print(f'{region.game_id}: staged main.dol ({patched})')
    for m in info.get('mods', []):
        print(f'  mod {m["name"]}: ' + ('; '.join(m['applied']) or 'no main.dol changes'))
        for s in m['skipped']:
            print(f'    skipped: {s}')
    for hk in info.get('hooks', []):
        print(f'  mod {hk["mod"]}: C++ hooks {os.path.basename(hk["file"])}')
    for line in info.get('module_report', []):
        print(f'  {line}')
    ins = info.get('inserted', []) + info.get('module_inserted', [])
    # (codes of a list built into main.dol run from where the list is: not in this area)
    end = max((int(c['cave'], 16) + 4 * len(c['words']) for c in ins if int(c['cave'], 16) < gecko.CAVE_END),
              default=gecko.CAVE_BASE)
    if end > gecko.CAVE_END:
        # the program writes the codes' words there (runtime/gecko/gecko.cpp): past CAVE_END
        # they would overwrite the OS's globals
        print(f'  warning: the inserted codes need {end - gecko.CAVE_BASE} bytes from {gecko.CAVE_BASE:08X}, more than '
              f'the {gecko.CAVE_END - gecko.CAVE_BASE} there are; the game will break. Use fewer codes.')
    opts = info.get('options', [])
    if opts:
        switched = len(info.get('switched', []))
        hooked = sum(1 for c in info.get('inserted', []) if c.get('option') is not None)
        print(f'  {len(opts)} game options: {switched} instructions and {hooked} inserted codes compiled both '
              f'ways, {len(info.get("restores", []))} data writes put back when turned off')
    emb = info.get('embedded_gecko')
    disc = 'code list built into main.dol'   # gecko.find_embedded's code name
    if emb:
        def count(key):
            return sum(1 for c in info.get(key, []) if c['code'] == disc)
        print(f'  the disc\'s own code list ({emb["lines"]} lines at {emb["gct_addr"]}, handler unhooked at '
              f'{", ".join(emb["unhooked"]) or "nowhere"}): {count("baked")} writes baked into main.dol, '
              f'{count("inserted")} assembly codes compiled into it, {count("module_baked")} writes and '
              f'{count("module_inserted")} assembly codes compiled into code modules, {count("runtime")} run by '
              f'the program every frame, {count("unsupported")} not supported')
        for u in info['unsupported']:
            if u['code'] == disc:
                print(f'    not supported: {u["reason"]}')
    for c in info.get('inserted', []):
        if c.get('option') is not None or c['code'] == disc:
            continue                     # counted above
        print(f'  inserted: {c["code"]}: assembly at {c["addr"]} ({len(c["words"])} words), '
              'recompiled into the function there')
        if c.get('guard'):
            print(f'    inside an if-block: it runs once the program reaches it with the if true, so put the '
                  f'same code file in gecko/{region.game_id}.ini next to the program (switch {c["guard"]})')
    # an option's data writes run in the program while it is on (nothing to do for them)
    option_codes = {ln[1:] for o in opts for ln in o['codes'].splitlines() if ln.startswith('$')}
    for r in info['runtime']:
        if r['code'] in option_codes or r['code'] == disc:
            continue
        print(f'  note: {r["code"]}: {r["lines"][0]}: {r["reason"]} - not baked in; it runs every frame '
              'when its code file is gecko/<game ID>.ini next to the program (runtime/gecko)')
    for u in info['unsupported']:
        if u['code'] != disc:
            print(f'  warning: {u["code"]}: {u["reason"]} (not applied)')


def main():
    present = [r for r in REGIONS if r.data_dir()]
    if not present:
        sys.exit('no installed release of this game (game/<game ID>/)')
    for r in present:
        report(r, stage(r, sys.argv[1:]))


if __name__ == '__main__':
    main()
