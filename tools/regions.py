# SPDX-License-Identifier: GPL-2.0-or-later
"""Lists the selected game's releases and tells where the build inputs of each one are found.

RECOMP_GAME picks the game (tools/game_config.py), and recipe.json supplies its releases, with
the reference release coming first. Per release (Region):

* where the disc is extracted: game/<ID>/ inside an install folder (first the hub's game
  folder, after it game/ in the checkout), or game/extracted/DATA if the ID is in its
  sys/boot.bin;
* read from the disc: sys/main.dol, and the symbol table and HOME menu module that the recipe
  names;
* modules of code linked while the game runs: the "module" / "modules" entries of the recipe;
* dumps of memory: out/<ID>/, or out/module_dump/<ID>/ (or module_dump/<ID>/ in the hub);
* staged main.dol carrying the patches that are turned on: out/<ID>/staging/main.dol;
* anything else produced for one release: out/<ID>/.

Each other program on the disc (Executable) counts as a release itself and is listed after
the release it belongs to.
"""
import json
import os

from game_config import CONFIG, ROOT
from recipes import HUB_GAMES, WORK   # noqa: E402  (out/ and generated/: the checkout, or a hub game's build folder)


def game_folder():
    """The game's own folder in the hub, games/<app_name without "Recomp">/ (runtime/
    game_folder.h), where a player's hub installs it: game/<ID>/ inside it."""
    app = CONFIG.get('app_name', '')
    return os.path.join(HUB_GAMES, app[:-len('Recomp')] if app.endswith('Recomp') else app)


def install_roots():
    """Where installed releases are looked for: the hub's game folder, then the flat game/
    folder (a source checkout, a standalone program)."""
    return [os.path.join(game_folder(), 'game'), os.path.join(ROOT, 'game')]


def new_install_root():
    """Where a new install of this game goes (tools/mod_release.py): the hub's game folder
    when the program folder is laid out that way (games/ exists), else game/."""
    return install_roots()[0] if os.path.isdir(HUB_GAMES) else install_roots()[1]


class Region:
    def __init__(self, game_id, name, ns, module=None, modules=None, base=None, launcher=None,
                 main_entries=None):
        self.game_id = game_id   # disc game ID (e.g. RENE8P)
        self.name = name         # release name (e.g. USA)
        self.ns = ns             # namespace of its generated code and its generated/ subfolder
        self._module = module    # recipe "module" entry, or None
        self._modules = modules or []   # recipe "modules" entries (each with a "name")
        # a mod release on top of another release's disc (Project+ on RSBE01): that disc's
        # game ID, and what the mod's launcher does (tools/stage.py launcher_codes)
        self.base = base
        self.launcher = launcher
        # recipe "main_entries": main.dol addresses this release's code lists jump to in the
        # middle of a function, made function starts like the program's "main" lines in
        # recomp_discovered.txt (that file is local, so a fresh checkout needs them here)
        self.main_entries = [int(a, 16) for a in main_entries or []]
        # Wii title ID: the 0x00010000 high word, the first four ID characters as the low word
        self.title_id = 0x00010000_00000000 | int.from_bytes(game_id[:4].encode('ascii'), 'big')

    def data_dir(self):
        """Where this release's disc is extracted; None if the release is not installed."""
        # an install folder named after the game ID
        for root in install_roots():
            path = os.path.join(root, self.game_id)
            if os.path.exists(os.path.join(path, 'sys', 'main.dol')):
                return path
        # the shared extraction folder, when the disc header there carries this game ID
        path = os.path.join(ROOT, 'game', 'extracted', 'DATA')
        boot = os.path.join(path, 'sys', 'boot.bin')
        if os.path.exists(boot):
            with open(boot, 'rb') as fp:
                if fp.read(6).decode('ascii', errors='replace') == self.game_id:
                    return path
        return None

    def base_dol(self):
        """The installed main.dol: read-only, never changed by the tools (the runtime reads it)."""
        return os.path.join(self.data_dir(), 'sys', 'main.dol')

    def dol(self):
        """The main.dol the recompiler reads: the staged copy with the enabled patches
        (out/<id>/staging/main.dol, tools/stage.py), or the installed one before staging."""
        staged = self.out('staging', 'main.dol')
        return staged if os.path.exists(staged) else self.base_dol()

    def sel(self):
        """The disc's symbol table (recipe.json symbol_file), or None if the game has none."""
        rel = CONFIG.get('symbol_file')
        return os.path.join(self.data_dir(), *rel.split('/')) if rel else None

    def rso(self):
        """The HOME menu module (recipe.json home_menu_rso), or None if the game has none."""
        rel = CONFIG.get('home_menu_rso')
        return os.path.join(self.data_dir(), *rel.split('/')) if rel else None

    def module(self):
        """The code module this release links at run time ({"file", "base", "bss",
        "code_hash"}, see tools/modules.py): the recipe's entry, else the one worked out
        here from a memory dump (out/<id>/module.json, tools/rel_dump.py / rso.py), or None."""
        if self._module:
            return self._module
        local = self.out('module.json')
        if os.path.exists(local):
            with open(local, encoding='utf-8') as fp:
                return json.load(fp)
        return None

    def recipe_modules(self):
        """The recipe's "modules" entries only (see modules())."""
        return self._modules

    def modules(self):
        """The modules this release links one at a time at the same place (recipe "modules":
        entries like "module"'s, each with a "name"), recompiled each on its own
        (tools/modules.py writes them to out/<id>/modules/<name>/); [] if none. Then the
        modules code mods change (tools/stage.py, staged.json "mod_modules": "<name>~<mod>",
        linked at the same place as the one they change), so the original and the modded
        one both run recompiled."""
        staged = self.out('staging', 'staged.json')
        extra = []
        if os.path.exists(staged):
            with open(staged, encoding='utf-8') as fp:
                extra = json.load(fp).get('mod_modules', [])
        return self._modules + extra

    def dump(self, name):
        """A memory dump (mem1_dump.bin / mem2_dump.bin) of this release: out/<id>/ (taken by
        hand), or out/module_dump/<id>/ or the hub's module_dump/<id>/ (saved by the program
        itself when it ran code it loads at run time that wasn't recompiled,
        runtime/cpu/cpu.cpp); None if none."""
        # (and the hub's own module_dump/, next to the program the player plays: where the
        # program saves it, runtime/cpu/cpu.cpp SaveModuleDump)
        for path in (self.out(name), os.path.join(ROOT, 'out', 'module_dump', self.game_id, name),
                     os.path.join(os.path.dirname(HUB_GAMES), 'module_dump', self.game_id, name)):
            if os.path.exists(path):
                return path
        return None

    def out(self, *name):
        """A path inside this region's output folder, WORK/out/<id>."""
        return os.path.join(WORK, 'out', self.game_id, *name)

    def __repr__(self):
        """A region prints as its game ID."""
        return str(self.game_id)


class Executable(Region):
    """Another program on a release's disc, run in main.dol's place (Zelda: Collector's
    Edition's games, each a DOL inside a .tgc file that the menu's exec loader starts;
    runtime/cpu/cpu.cpp). Recompiled like a release of its own, named
    "<release game ID>~<name>" (the runtime finds the file by that name in the install:
    exec_name), with its own column of game addresses (tools/game_addrs.py finds its SDK
    functions with tools/sdk_find.py). Every program on the disc is one (found_programs);
    a recipe release entry "executables": ["zlj_f", ...] or [{"name": ..., "file":
    "files/zlj_f.tgc"}] names one the search can't find."""

    def __init__(self, parent, name, file=None):
        super().__init__(f'{parent.game_id}~{name}', f'{parent.name} {name}',
                         f'{parent.ns}_{"".join(c if c.isalnum() else "_" for c in name.lower())}')
        self.parent = parent
        self.exec_name = name
        self.exec_file = file   # path in the install; found by name when None

    def data_dir(self):
        return self.parent.data_dir()

    def source_file(self):
        """The executable in the install: the recipe's file, else files/**/<name>.tgc|.dol."""
        root = self.data_dir()
        if not root:
            return None
        if self.exec_file:
            return os.path.join(root, *self.exec_file.split('/'))
        wanted = self.exec_name
        for folder, _subdirs, files in os.walk(os.path.join(root, 'files')):
            for fname in files:
                stem = os.path.splitext(fname)[0]
                if stem == wanted and fname.lower().endswith(PROGRAM_EXTS):
                    return os.path.join(folder, fname)
        return None   # (no such program in the install)

    def base_dol(self):
        """The executable's DOL, extracted (from a .tgc, or made of an .elf: tools/tgc.py) to
        out/<id>/exec/main.dol."""
        import tgc
        src = self.source_file()
        if not src:
            raise FileNotFoundError(f'{self.game_id}: no {self.exec_name}.tgc, .dol or .elf in the install')
        out = self.out('exec', 'main.dol')
        data = tgc.program_of(src)
        if data is None:
            raise ValueError(f'{self.game_id}: {src} is not a program')
        if not os.path.exists(out) or open(out, 'rb').read() != data:
            os.makedirs(os.path.dirname(out), exist_ok=True)
            with open(out, 'wb') as fp:
                fp.write(data)
        return out

    def sel(self):
        return None

    def rso(self):
        return None

    def module(self):
        return None

    def dump(self, name):
        return None


PROGRAM_EXTS = ('.dol', '.tgc', '.elf')
NOTED_EXECUTABLES = 'recomp_executables.txt'   # in the install: programs the runtime saw run


def exec_name(rel, stems):
    """The name a program file gets ("<release ID>~<name>"): its file name without the
    extension when no other program file on the disc has that one, else its path under files/
    with '/' as '+' (NFS Underground 2 has Speed.dol and Speed.elf). runtime/cpu/cpu.cpp finds
    the file again by it: a name with '+' or '.' is a path, otherwise a file name."""
    stem = os.path.splitext(os.path.basename(rel))[0]
    if stems.get(stem.lower(), 0) == 1:
        return stem
    return rel[len('files/'):].replace('/', '+')


def found_programs(parent):
    """The disc's other programs, as [(name, path in the install)]: every .dol/.tgc/.elf
    under files/ that is a program (tools/tgc.py is_program) and not a copy of main.dol or of
    one found before it (same_program: many discs carry a leftover default.dol, Speed.dol or
    debug .elf with main.dol's code), plus the ones the runtime noted it ran
    (recomp_executables.txt in the install, runtime/cpu/cpu.cpp). Most of a game's code is
    there to be run, so all of them are recompiled up front, not after a first slow run.
    The work is cached in out/<id>/programs.json while the files stay the same."""
    import tgc
    root = parent.data_dir()
    if not root or not os.path.isdir(os.path.join(root, 'files')):
        return []
    files = []
    for d, dirs, names in os.walk(os.path.join(root, 'files')):
        dirs.sort()
        for n in sorted(names):
            if os.path.splitext(n)[1].lower() in PROGRAM_EXTS:
                files.append(os.path.relpath(os.path.join(d, n), root).replace('\\', '/'))
    noted_path = os.path.join(root, NOTED_EXECUTABLES)
    noted = []
    if os.path.exists(noted_path):
        with open(noted_path, encoding='utf-8') as fp:
            for line in fp:
                rel = line.strip().replace('\\', '/')
                if rel and not rel.startswith('#') and os.path.isfile(os.path.join(root, rel)):
                    noted.append(rel)
                    if rel not in files:
                        files.append(rel)
    if not files:
        return []
    # the same files as last time: the same answer
    def key(rel):
        st = os.stat(os.path.join(root, rel))
        return f'{rel}:{st.st_size}:{int(st.st_mtime)}'
    # (with the noted ones: a program noted since must be looked at again)
    sig = '|'.join([key('sys/main.dol')] + [key(r) for r in files] + ['noted:' + r for r in noted])
    cache = parent.out('programs.json')
    if os.path.exists(cache):
        with open(cache, encoding='utf-8') as fp:
            got = json.load(fp)
        if got.get('sig') == sig:
            return [tuple(p) for p in got['programs']]
    kept = []   # (rel, dol)
    main = tgc.program_of(os.path.join(root, 'sys', 'main.dol'))
    for rel in files:
        dol = tgc.program_of(os.path.join(root, rel))
        if dol is None:
            continue
        if (main and tgc.same_program(dol, main)) or any(tgc.same_program(dol, k) for _, k in kept):
            continue
        kept.append((rel, dol))
    stems = {}
    for rel, _ in kept:
        s = os.path.splitext(os.path.basename(rel))[0].lower()
        stems[s] = stems.get(s, 0) + 1
    programs = [(exec_name(rel, stems), rel) for rel, _ in kept]
    os.makedirs(os.path.dirname(cache), exist_ok=True)
    with open(cache, 'w', encoding='utf-8') as fp:
        json.dump({'sig': sig, 'programs': programs}, fp, indent=1)
    return programs


def _executables(parent, entries):
    """The release's other programs: the recipe's "executables" (for a program the search
    below can't find or name), then every program found on the disc (found_programs)."""
    out = [Executable(parent, e) if isinstance(e, str) else Executable(parent, e['name'], e.get('file'))
           for e in entries or []]
    taken = {e.exec_name.lower() for e in out}
    have = {os.path.normcase(f) for f in (e.source_file() for e in out) if f}
    root = parent.data_dir()
    for name, rel in found_programs(parent):
        if name.lower() in taken or os.path.normcase(os.path.join(root, *rel.split('/'))) in have:
            continue
        out.append(Executable(parent, name, rel))
    return out


# The first release in recipe.json is the reference release (runtime addresses are written down for it).
# A release's other programs (recipe "executables") follow it.
REGIONS = []
for _r in CONFIG['releases']:
    _region = Region(_r['game_id'], _r['name'], _r['ns'], _r.get('module'), _r.get('modules'), _r.get('base'),
                     _r.get('launcher'), _r.get('main_entries'))
    REGIONS += [_region] + _executables(_region, _r.get('executables'))
REFERENCE = REGIONS[0]   # the release whose addresses are written down


def by_id(game_id):
    """The release (or other program) with this game ID; KeyError when there is none."""
    matching_entries = (release_entry for release_entry in REGIONS if release_entry.game_id == game_id)
    first_entry = next(matching_entries, None)
    if first_entry is None:
        raise KeyError(game_id)
    return first_entry
