"""Recompiles code modules (.rel) wherever the game happens to load them.

  RECOMP_GAME=<game> python tools/rel_modules.py GAMEID     (tools/build_generated.py runs it)
  python tools/rel_modules.py --help

Many games load code from .rel files while running (Brawl: one per fighter, stage and menu,
126 in all) and put each wherever their memory allows, so the address changes from run to
run. tools/modules.py handles modules that always land at one place; this handles the rest,
with no memory dump and nothing to write down per game:

1. Each .rel is linked at a stand-in address (CANON_BASE): relocations against main.dol get
   their real values (main.dol never moves), the ones against the module itself get stand-in
   addresses, and the ones against other modules get placeholders.
2. The linked code is analysed like any module (functions, jump tables).
3. Every instruction whose value the game's OSLink fills in at load time (relocations
   against the module itself or another module) is listed in "dyn": the recompiled code
   reads that value from the instruction in memory while it runs (an address half from a
   lis/addi/ori or a load/store offset: "imm"; a branch into another module: "rel24"), so
   it is right wherever the modules are. Return addresses and jump-table cases are worked
   out from where the module really is (g_ppcModDelta, set by the runtime).
4. The hash the runtime checks the module in memory against leaves those words out
   ("masked"): it is the same before and after linking, at any address.

Which files: for another program on the disc (a .tgc, tools/regions.py Executable), the .rel
files on that .tgc's own disc and in its uncompressed RARC archives (tools/rarc.py). A module
file may be .rel, .rel.LZ (Nintendo LZ77, tools/lz.py; New Super Mario Bros. Wii) or .rel.szs
(Yaz0, tools/yaz0.py; Animal Crossing's foresta.rel.szs). Otherwise recipe.json
"relocatable_modules": a list of install folders (every .rel in them), or false for none.
Without it, every .rel file of the install that no "module" or "modules" entry names (those
load at one place: tools/modules.py). Also the modules inside the archives recipe.json
"module_archives" lists (Brawl .pac files, tools/brawl_arc.py), as "<archive>:<index>"
(named <archive>_<index>), and those inside the install's archives of modules (a .arc/.szs
with "rel" in its name, RARC or U8: Skyward Sword's files/rels.arc), as "<archive>:<path in
it>" (named after the file), each unless the same file is there loose.

Writes out/<id>/relmods/<name>/image.bin, functions.json, info.json per module (skipped when
the file and this tool's version are unchanged) and out/<id>/relmods/index.json.
"""
import functools
import hashlib
import json
import os
import struct
import sys

if __name__ == '__main__' and ('-h' in sys.argv or '--help' in sys.argv):
    print(__doc__)
    sys.exit(0)
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import brawl_arc                                                  # noqa: E402
import rarc                                                       # noqa: E402
import rel_link                                                   # noqa: E402
import tgc                                                        # noqa: E402
import yaz0                                                       # noqa: E402
import lz                                                         # noqa: E402
from pool import process_pool   # noqa: E402  (threads on Android, tools/pool.py)
from rel_link import (R_PPC_ADDR16, R_PPC_ADDR16_HA, R_PPC_ADDR16_HI, R_PPC_ADDR16_LO,   # noqa: E402
                      R_PPC_REL24, R_DOLPHIN_END, R_DOLPHIN_NOP, R_DOLPHIN_SECTION)

CANON_BASE = 0x81000000   # stand-in load address: within branch reach of main.dol (+-32 MiB)
PLACEHOLDER_CALL = 0x80004000   # stand-in target of a branch into another module (main.dol's start)
VERSION = 6               # bump when the output changes, so existing modules are redone

IMM_TYPES = (R_PPC_ADDR16, R_PPC_ADDR16_LO, R_PPC_ADDR16_HI, R_PPC_ADDR16_HA)
RELATIVE_TYPES = (R_PPC_REL24, rel_link.R_PPC_REL14, rel_link.R_PPC_REL14_BRTAKEN, rel_link.R_PPC_REL14_BRNTAKEN)


def link_canonical(rel):
    """Links a .rel at CANON_BASE (its .bss right after the file). Returns (LinkedModule,
    dyn {code address: 'imm' | 'rel24'}, masked [code addresses], problems [str])."""
    (mod_id, _n, _p, nsec, secoff, _name, _ns, _ver, bss_size, _ro, impoff, impsize) = struct.unpack_from('>12I', rel, 0)
    base = CANON_BASE
    bss = (base + len(rel) + 31) & ~31
    secs, addr = [], {}
    for i in range(nsec):
        off, size = struct.unpack_from('>II', rel, secoff + 8 * i)
        execu = bool(off & 1)
        off &= ~1
        if off:
            a, data = base + off, bytearray(rel[off:off + size])
        elif size:
            a, data = bss, None
        else:
            a, data = 0, None
        secs.append([a, size, execu, data])
        addr[i] = a
    dyn, masked, problems, dol_calls, ext_refs = {}, set(), [], set(), set()
    for k in range(impsize // 8):
        imp_id, p = struct.unpack_from('>II', rel, impoff + 8 * k)
        sec, pos = 0, 0
        while True:
            off, typ, rsec, addend = struct.unpack_from('>HBBI', rel, p)
            p += 8
            pos += off
            if typ == R_DOLPHIN_END:
                break
            if typ == R_DOLPHIN_SECTION:
                sec, pos = rsec, 0
                continue
            if typ == R_DOLPHIN_NOP:
                continue
            P = secs[sec][0] + pos
            if imp_id == 0:
                S = addend                                   # main.dol: the real address
            elif imp_id == mod_id:
                S = (addr[rsec] + addend) & 0xFFFFFFFF       # itself: the stand-in address
            else:
                S = PLACEHOLDER_CALL if typ == R_PPC_REL24 else 0   # another module: placeholder
                if typ in (R_PPC_REL24, rel_link.R_PPC_ADDR32):
                    ext_refs.add((imp_id, rsec, addend))   # a call or pointer into it
            rel_link.apply_reloc(secs[sec], pos, typ, S, P)
            if imp_id == 0 and typ == rel_link.R_PPC_ADDR32:
                dol_calls.add(addend)   # maybe a pointer to a main.dol function (a callback)
            if not secs[sec][2] or (imp_id == mod_id and typ == R_PPC_REL24):
                continue   # data, or a branch within the module: the same at any load address
            insn = P & ~3
            if imp_id == 0:
                # main.dol never moves: an absolute value is the same anywhere; a branch to it
                # is relative, so its word changes with the load address (left out of the
                # hash) but the target is known now (recompiled as a direct call)
                if typ in RELATIVE_TYPES:
                    masked.add(insn)
                    dol_calls.add(addend)
                continue
            masked.add(insn)
            if typ in IMM_TYPES and (P & 3) == 2:
                dyn[insn] = 'imm'
            elif typ == R_PPC_REL24 and imp_id != mod_id:
                dyn[insn] = 'rel24'
            else:
                problems.append(f'relocation type {typ} at {insn:08x} in code')
    m = rel_link.LinkedModule(mod_id, [(i, a, s, x, d) for i, (a, s, x, d) in enumerate(secs)])
    # A branch out of the module that no relocation fills in was resolved when the module was
    # built, for the one place the game always loads it (Brawl's menus call main.dol's memcpy
    # like that): its target depends on where the module is, so it is worked out from the
    # branch in memory when it runs, like a branch into another module
    begin, end, _ = m.code_range()
    for _, a, s, x, d in m.sections:
        if not x or d is None:
            continue
        for o in range(0, s, 4):
            w = struct.unpack_from('>I', d, o)[0]
            if (w >> 26) != 18 or (w & 2) or (a + o) in masked:
                continue
            li = w & 0x03FFFFFC
            li -= 0x04000000 if li & 0x02000000 else 0
            t = (a + o + li) & 0xFFFFFFFF
            if not begin <= t < end:
                dyn[a + o] = 'rel24'
    m.dol_calls = sorted(dol_calls)   # main.dol addresses its code branches to
    m.ext_refs = sorted(ext_refs)     # (module id, section, offset) it calls or points at
    return m, dyn, sorted(masked), problems


def masked_hash(img, begin, masked):
    """FNV-1a 64 of the code with the words the game's linker fills in zeroed (as the runtime
    computes it on the module in memory)."""
    b = bytearray(img)
    for a in masked:
        b[a - begin:a - begin + 4] = b'\0\0\0\0'
    return rel_link.fnv1a64(b)


@functools.lru_cache(maxsize=2)
def _disc_archive(full):
    """The files of a RARC/U8 archive of the install (kept: Skyward Sword's rels.arc, 12 MB, is
    read once for all the modules in it)."""
    with open(full, 'rb') as fp:
        return rarc.files(fp.read())


def disc_archive_files(root, have):
    """The .rel files inside the install's archives of modules, as "<archive>:<path in it>",
    leaving out any that is the same file as one in `have` (loose .rel paths). An archive of
    modules is a .arc/.szs file with "rel" in its name (Skyward Sword's files/rels.arc, a U8
    archive; The Wind Waker's RELS.arc, a RARC one): the many model and stage archives of a
    disc are passed over without being read."""
    same = {hashlib.sha1(read_file(root, p)).digest() for p in have}
    out = []
    for folder, _, names in os.walk(root):
        for n in sorted(names):
            low = n.lower()
            if 'rel' not in low or not low.endswith(('.arc', '.szs')):
                continue
            full = os.path.join(folder, n)
            with open(full, 'rb') as fp:
                if not rarc.is_archive(fp.read(4)):
                    continue
            try:
                members = _disc_archive(full)
            except (ValueError, struct.error, IndexError):
                continue   # (not an archive after all)
            rel = os.path.relpath(full, root).replace(os.sep, '/')
            for m, data in sorted(members.items()):
                if not is_rel_name(m.rsplit('/', 1)[-1]):
                    continue
                if hashlib.sha1(_unpack(m, data)).digest() not in same:
                    out.append(f'{rel}:{m}')
    return sorted(out)


def _unpack(name, data):
    """A module file's bytes as the game links them (LZ / Yaz0 decompressed)."""
    if name.lower().endswith('.lz') and lz.is_lz(data):
        return lz.decompress(data)
    return yaz0.decompress(data) if yaz0.is_yaz0(data) else data


def read_file(root, path):
    """A module's bytes: an install-relative path, "<archive>.pac:<index>" for one inside a
    Brawl archive (tools/brawl_arc.py), or "<program>.tgc><path>" for one on a .tgc's own disc
    (tools/tgc.py: the Wind Waker demo's on Zelda: Collector's Edition). Yaz0-compressed
    files (those demo modules) are decompressed: the game decompresses them before it links
    them, so the module in memory is the decompressed one."""
    if '>' in path:
        container, inner = path.split('>', 1)
        inner, _, member = inner.partition(':')
        data = _tgc_file(os.path.join(root, *container.split('/')), inner)
        if member:   # in a RARC archive there (tools/rarc.py)
            data = rarc.files(data)[member]
    else:
        name, _, inner = path.partition(':')
        if inner and not inner.isdigit():   # a file in a RARC/U8 archive on the disc
            data = _disc_archive(os.path.join(root, *name.split('/')))[inner]
        else:
            data = open(os.path.join(root, *name.split('/')), 'rb').read()
            data = brawl_arc.read(data, int(inner)) if inner else data
    # (New Super Mario Bros. Wii's rels/*.rel.LZ: tools/lz.py; Yaz0: tools/yaz0.py)
    return _unpack(path, data)


def archived_files(root, have):
    """The modules inside the recipe's "module_archives" (install-relative .pac paths) that this
    install has, as "<archive>:<index>", leaving out any that is the same file as one in
    `have` (loose .rel paths): Project+ keeps its Syringe loader's core in common2.pac, next to
    copies of modules it also has as files."""
    from game_config import CONFIG
    same = {hashlib.sha1(read_file(root, p)).digest() for p in have}
    out = []
    for arc in CONFIG.get('module_archives') or []:
        full = os.path.join(root, *arc.split('/'))
        if not os.path.exists(full):
            continue
        for index, _, data in brawl_arc.entries(open(full, 'rb').read()):
            if brawl_arc.rel_id(data) is not None and hashlib.sha1(data).digest() not in same:
                out.append(f'{arc}:{index}')
    return out


def wanted_files(region):
    """Install-relative paths of the .rel files to recompile this way (see the module doc),
    then the modules inside the recipe's "module_archives". For another program on the disc
    (tools/regions.py Executable): the .rel files on its .tgc's own disc (the recipe's
    settings are the release's main program's)."""
    from regions import Executable
    if isinstance(region, Executable):
        return program_files(region)
    found = loose_files(region)
    if found is None:
        return []
    return found + archived_files(region.data_dir(), found) + disc_archive_files(region.data_dir(), found)


@functools.lru_cache(maxsize=4)
def _tgc_file(path, inner):
    """A file of a .tgc's own disc (kept: RELS.arc is read once for all the modules in it)."""
    return tgc.read_file(path, inner)


def _rarc_rels(path, inner, off, size):
    """The .rel files in an archive on a .tgc's own disc, if it is an uncompressed RARC
    archive whose names include ".rel" (looked at from its header and names alone: the many
    model and stage archives are passed over without being read whole), else []."""
    with open(path, 'rb') as fp:
        fp.seek(off)
        head = fp.read(0x40)
        if size < 0x40 or not rarc.is_rarc(head):
            return []
        str_size, str_off = struct.unpack_from('>2I', head, 0x30)
        fp.seek(off + 0x20 + str_off)
        if b'.rel\0' not in fp.read(min(str_size, size)):
            return []
    return sorted(p for p in rarc.files(_tgc_file(path, inner)) if p.lower().endswith('.rel'))


def program_files(region):
    """The .rel files on the own disc of another program's .tgc, as "<.tgc path>><path>"
    (install-relative), and those in its RARC archives, as "<.tgc path>><archive>:<path>": the
    modules that program links while it runs (the Wind Waker demo on Zelda: Collector's Edition
    has 234 in rels/ and 180 in RELS.arc, all Yaz0-compressed). A program in a .dol or .elf
    shares the release's disc and has none of its own."""
    src = region.source_file()
    if not src:
        return []
    container = os.path.relpath(src, region.data_dir()).replace(os.sep, '/')
    own = tgc.files(src)
    out = [f'{container}>{p}' for p in sorted(own) if p.lower().endswith('.rel')]
    for p, (off, size) in sorted(own.items()):
        if p.lower().endswith('.arc'):
            out += [f'{container}>{p}:{m}' for m in _rarc_rels(src, p, off, size)]
    return out


def loose_files(region):
    """The .rel files of wanted_files (None: the recipe turns these modules off)."""
    from game_config import CONFIG
    root = region.data_dir()
    setting = CONFIG.get('relocatable_modules')
    if setting is False:
        return None
    found = []
    if isinstance(setting, list):
        for folder in setting:
            full = os.path.join(root, *folder.split('/'))
            found += [f'{folder}/{n}' for n in sorted(os.listdir(full)) if is_rel_name(n)]
        return found
    # default: every .rel file no "module"/"modules" entry names
    named = set()
    for e in ([region.module()] if region.module() else []) + region.recipe_modules():
        if e and e.get('file'):
            named.add(e['file'].split(':')[0].lower())
    for folder, _, names in os.walk(root):
        for n in sorted(names):
            if is_rel_name(n):
                p = os.path.relpath(os.path.join(folder, n), root).replace(os.sep, '/')
                if p.lower() not in named:
                    found.append(p)
    return sorted(found)


def is_rel_name(name):
    """A code module's file name: .rel, .rel.LZ (Nintendo LZ77-compressed, tools/lz.py) or
    .rel.szs (Yaz0-compressed, tools/yaz0.py: Animal Crossing's whole game is foresta.rel.szs,
    which its own loader decompresses and links)."""
    n = name.lower()
    return n.endswith('.rel') or n.endswith('.rel.lz') or n.endswith('.rel.szs')


def _strip_packing(name):
    """A module file's name without its compression suffix (.LZ, .szs): foresta.rel.szs ->
    foresta.rel."""
    low = name.lower()
    for ext in ('.lz', '.szs'):
        if low.endswith('.rel' + ext):
            return name[:-len(ext)]
    return name


def cname(path):
    """A module's name: its file name without .rel (made unique with its folder if needed);
    one inside an archive: the archive's name and its index (common2_18)."""
    if '>' in path:   # on a .tgc's own disc (in an archive there): its own name
        return os.path.splitext(os.path.basename(path.split('>', 1)[1].split(':')[-1]))[0]
    name, _, inner = path.partition(':')
    if inner and not inner.isdigit():   # in a disc archive: its own name
        return os.path.splitext(os.path.basename(_strip_packing(inner)))[0]
    stem = os.path.splitext(os.path.basename(_strip_packing(name)))[0]
    return f'{stem}_{inner}' if inner else stem


def long_name(path):
    """The name with the folders in it, for two modules whose cname is the same."""
    if '>' in path:
        return path.split('>', 1)[1].rsplit('.', 1)[0].replace('/', '_').replace(':', '_').replace('.', '_')
    name, _, inner = path.partition(':')
    stem = _strip_packing(name).rsplit('.', 1)[0].replace('/', '_')
    if inner and not inner.isdigit():   # in a disc archive: the archive's and its own path
        inner = _strip_packing(inner).rsplit('.', 1)[0].replace('/', '_').replace('.', '_')
    return f'{stem}_{inner}' if inner else stem


def build(job):
    """Worker: link, analyse and write one module. job = (game id, install path, file, outdir,
    baked, seeds, fn_names): baked = [(stand-in address, bytes hex)], Gecko writes into its
    code (tools/stage.py "module_baked"), applied to the code that is recompiled (the hash stays
    the original's: the code in memory is the unchanged module); seeds = stand-in addresses
    other modules call or point at, or a decompilation's function starts; fn_names =
    {stand-in address hex: name} from the decompilation (tools/dtk_symbols.py)."""
    game_id, root, path, outdir, baked, seeds, fn_names = job
    from regions import by_id
    from modules import write_module
    rel = read_file(root, path)
    sha = hashlib.sha1(rel).hexdigest()
    # what changes the output besides the file: the Gecko writes, the addresses other
    # modules call and the decompilation's symbols (function starts, names)
    baked_sha = (hashlib.sha1(json.dumps([baked, seeds, fn_names]).encode()).hexdigest()
                 if baked or seeds or fn_names else '')
    info_path = os.path.join(outdir, 'info.json')
    if os.path.exists(info_path):
        cur = json.load(open(info_path))
        if cur.get('file_sha1') == sha and cur.get('version') == VERSION and cur.get('baked_sha1', '') == baked_sha:
            return path, 'up to date', 0
    try:
        m, dyn, masked, problems = link_canonical(rel)
        begin, end, img = m.code_range()
    except (ValueError, struct.error, IndexError, KeyError) as e:
        return path, f'not linked ({e}); it will be interpreted', -1
    # Words the code list changes are left out of the hash too: the code list may write them
    # into the module in memory before the runtime first checks it (a code list writing
    # sora_melee while it loads), and the recompiled code already has the change.
    for a, data in baked or ():
        for w in range(a & ~3, a + max(4, len(data) // 2), 4):
            if begin <= w < end and w not in masked:
                masked.append(w)
    # Between two code sections (Project+'s sora_menu_title_sunset has a second one after its
    # data) the game keeps the data sections, which the image has as zeros and which change
    # while it runs: left out of the hash, or the module never matches
    code = [(a, a + s) for _, a, s, x, d in m.sections if x and s]
    in_code = lambda w: any(s <= w < e for s, e in code)
    masked_set = set(masked)
    masked += [w for w in range(begin, end, 4) if not in_code(w) and w not in masked_set]
    masked.sort()
    hash_ = masked_hash(img, begin, masked)
    if baked:
        b = bytearray(img)
        for a, data in baked:
            data = bytes.fromhex(data)
            if data and begin <= a and a + len(data) <= end:
                b[a - begin:a - begin + len(data)] = data
                # the instructions it replaces don't read a linked value any more
                for w in range(a & ~3, a + len(data), 4):
                    dyn.pop(w, None)
        img = bytes(b)
    data = [(a, bytes(d)) for _, a, s, x, d in m.sections if s and not x and d is not None]
    extra = {'module': m.id, 'name': cname(path), 'file': path, 'file_sha1': sha, 'version': VERSION,
             'relocatable': True, 'masked_hash': hash_, 'baked_sha1': baked_sha, 'baked': len(baked or []),
             'masked': masked, 'dyn': {f'{a:08x}': k for a, k in sorted(dyn.items())}, 'problems': problems,
             'dol_calls': m.dol_calls}
    import contextlib
    import io
    with contextlib.redirect_stdout(io.StringIO()):   # write_module prints the function count
        write_module(by_id(game_id), begin, img, data, extra, outdir, seeds or ())
    funcs = json.load(open(os.path.join(outdir, 'functions.json')))
    if fn_names:
        # the decompilation's names (tools/dtk_symbols.py)
        for f in funcs:
            n = fn_names.get(f'{f["start"]:08x}')
            if n:
                f['name'] = n
        json.dump(funcs, open(os.path.join(outdir, 'functions.json'), 'w'))
    nfun = len(funcs)
    return path, f'{len(img):,} bytes of code, {nfun} functions, {len(dyn)} values filled in at load time' + \
        (f', {len(problems)} unsupported relocations' if problems else ''), nfun


def module_names(files):
    """The out/<id>/relmods/ folder name of each file of wanted_files: its name, or with its
    folder in it when two folders have a file of that name."""
    names = [cname(p) for p in files]
    dup = {n for n in names if names.count(n) > 1}
    return [cname(p) if cname(p) not in dup else long_name(p) for p in files]


def main():
    from regions import by_id
    region = by_id(sys.argv[1])
    files = wanted_files(region)
    names = module_names(files)
    root = region.data_dir()
    # Gecko writes into the modules' code (tools/stage.py, run first by build_generated.py)
    staged = region.out('staging', 'staged.json')
    baked = {}
    if os.path.exists(staged):
        st = json.load(open(staged))
        for e in st.get('module_baked', []):
            baked.setdefault(e['module'], []).append((int(e['addr'], 16), e['bytes']))
        # inserted assembly: its hook word is only left out of the hash (no bytes to apply)
        for e in st.get('module_inserted', []):
            baked.setdefault(e['module'], []).append((int(e['addr'], 16), ''))
        # writes inside an if-block (compiled both ways, tools/recomp.py): each word only left
        # out of the hash (empty bytes: nothing applied)
        for e in st.get('module_switched', []):
            for k in range(0, len(e['bytes']) // 2, 4):
                baked.setdefault(e['module'], []).append((int(e['addr'], 16) + k, ''))
    # instructions a plugin loader patches while playing (tools/patch_sites.py): the code
    # checks them itself, so they are left out of the hash too (the patched module still
    # counts as the recompiled one)
    import patch_sites
    for mod, addrs in patch_sites.load(region).items():
        for a in sorted(addrs) if mod else ():
            baked.setdefault(mod, []).append((a, ''))
    # and the words code lists keep data in (recipe "module_data")
    for mod, addrs in patch_sites.module_data().items():
        for a in sorted(addrs):
            baked.setdefault(mod, []).append((a, ''))
    entries = patch_sites.module_entries(region)
    # the addresses modules call or point at in other modules (module id, section, offset):
    # function starts there, which its own analysis can't see (nothing in it calls them)
    linked = {}
    for p in files:
        try:
            linked[p] = link_canonical(read_file(root, p))[0]
        except (ValueError, struct.error, IndexError, KeyError):
            pass
    refs = {}
    for m in linked.values():
        for mid, sec, off in m.ext_refs:
            refs.setdefault(mid, set()).add((sec, off))
    # The game itself may also reach a module by a fixed address, as if it were main.dol's
    # (Brawl's menus call sora_melee, which always lands at the same place, that way): those
    # targets, in a module whose usual address the recipe gives ("module_addresses")
    from game_config import CONFIG
    usual = {k: int(v, 16) for k, v in (CONFIG.get('module_addresses') or {}).items()}
    fixed = sorted({a for m in linked.values() for a in m.dol_calls})
    import dtk_symbols
    seeds, fn_names = {}, {}
    for p, m in linked.items():
        secs = {i: a for i, a, s, x, d in m.sections if x}
        s = {secs[sec] + off for sec, off in refs.get(m.id, ()) if sec in secs}
        # a decompilation's symbols for this exact file (recipe "symbols"): its function
        # starts (.text: the module's code section) and names
        text = min(secs.values()) if secs else None
        syms = dtk_symbols.module_symbols(cname(p), read_file(root, p))
        for sec, off, _, nm in syms:
            if sec == '.text' and text is not None:
                s.add(text + off)
                if nm:
                    fn_names.setdefault(p, {})[text + off] = nm
        lo = usual.get(cname(p))
        if lo is not None:
            begin, end, _ = m.code_range()
            s |= {a - lo + begin for a in fixed if lo <= a < lo + (end - begin)}
        # where other code enters it mid-function (a plugin calling the rest of a function it
        # hooked; tools/patch_sites.py module_entries)
        s |= entries.get(names[files.index(p)], set())
        seeds[p] = sorted(s)
    jobs = [(region.game_id, root, p, region.out('relmods', n), baked.get(n), seeds.get(p),
             {f'{a:08x}': v for a, v in fn_names.get(p, {}).items()})
            for p, n in zip(files, names)]
    if jobs:
        with process_pool(max(1, min(len(jobs), (os.cpu_count() or 2) - 1))) as pool:
            for path, what, _ in pool.imap(build, jobs):
                print(f'{region.game_id}: {path}: {what}')
    if not jobs and not os.path.exists(region.out('relmods')):
        return   # a game without such modules: nothing to write
    os.makedirs(region.out('relmods'), exist_ok=True)
    # the list the recompiler reads (modules that didn't link are left out)
    ok = [n for n, j in zip(names, jobs) if os.path.exists(os.path.join(j[3], 'info.json'))]
    with open(region.out('relmods', 'index.json'), 'w') as fp:
        json.dump(ok, fp)
    # the main.dol addresses the modules branch to or point at: function starts for the
    # analysis of main.dol (tools/analyze.py; some are only ever reached from modules).
    # Rewritten only when it changes, so build_generated.py reanalyses only then.
    calls = sorted({a for n in ok for a in json.load(open(region.out('relmods', n, 'info.json'))).get('dol_calls', [])})
    path = region.out('relmods', 'dol_calls.json')
    if not os.path.exists(path) or json.load(open(path)) != calls:
        with open(path, 'w') as fp:
            json.dump(calls, fp)
    print(f'{region.game_id}: {len(ok)} modules recompiled for any load address')


if __name__ == '__main__':
    main()
