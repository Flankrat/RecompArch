# SPDX-License-Identifier: GPL-3.0-or-later
"""Code mods: the parts of a mod folder that change the game's code, so they only work when
the game is built with them.

  python tools/code_mods.py MOD_FOLDER [MOD_FOLDER ...]
      prints what each mod has and whether it is an asset, code or hybrid mod
  python tools/code_mods.py --help

A mod folder (mods/<name>/) can hold, besides replacement game files:
  main.dol (or sys/main.dol)        a whole replacement main.dol
  main.dol.<bps|ups|ips|xdelta|vcdiff>, or an unnamed *.bps / *.ups (top level or patches/)
                                    patches for main.dol; BPS and UPS say (by CRC32) which
                                    file they are for, so an unnamed one is applied to the
                                    release's main.dol it fits
  *.rel / *.rso, or a patch named after one (rel/aaa.rel.xdelta)
                                    code modules the game links at run time: the build
                                    recompiles the modded module next to the original
  <file>.<bps|ups|ips|xdelta|vcdiff> for another game file: not a code part (the program
                                    applies it when it loads the file)
  gecko/*.gct|.txt|.ini, *.gct      Gecko codes (an .ini named for a game ID only counts for
                                    that release); like --gecko on the build
  hooks/*.cpp                       C++ hooks (RECOMP_HOOK_BEFORE / _AFTER / _REPLACE, see
                                    runtime/cpu/recomp_hooks.h), compiled into the program
Unnamed IPS/xdelta patches and .ppf (disc images) are reported as not used (patch_kind).
An optional mod.json can name them instead (paths relative to the mod folder):
  {"title": ..., "author": ..., "version": ..., "description": ..., "releases": [game IDs],
   "code": {"dol": "main.dol", "patches": [...], "gecko": [...], "hooks": [...], "modules": [...]}}
When mod.json has "code", only what it names counts. runtime/mods/mods.cpp sorts mods the
same way for the Mods tab ([Asset], [Code], [Hybrid]).

The build takes code mods with --mod <folder> (tools/build_generated.py, tools/stage.py),
in load order: the first mod's patches and main.dol come first.
"""
import hashlib
import json
import os
import sys

PATCH_EXTS = ('.bps', '.ups', '.ips', '.xdelta', '.xdelta3', '.vcdiff')
GECKO_EXTS = ('.gct', '.txt', '.ini')
MODULE_EXTS = ('.rel', '.rso')   # code the game links at run time (docs/adding-a-game.md)
DOC_EXTS = ('.txt', '.md', '.pdf', '.png', '.jpg', '.jpeg', '.url')   # at the mod's top level: about the mod


def patch_kind(rel):
    """What a patch file in a mod is for, by its path inside the mod ('/'-separated):
    'dol' (main.dol: named main.dol.<ext>, or an unnamed .bps/.ups at the top or in patches/,
    applied by its checksum), 'module' (named after a .rel/.rso), 'asset' (named after any
    other file: the program applies it when the game loads the file), or None (not used:
    an unnamed IPS/xdelta says nothing about its file, .ppf is for disc images).
    runtime/mods/code_mods.cpp has the same rules."""
    low = rel.lower()
    ext = os.path.splitext(low)[1]
    if ext not in PATCH_EXTS:
        return None
    target = low[:-len(ext)]
    for prefix in ('files/', 'patches/'):
        if target.startswith(prefix):
            target = target[len(prefix):]
    last = target.rsplit('/', 1)[-1]
    if last == 'main.dol':
        return 'dol'
    if last.endswith(MODULE_EXTS):
        return 'module'
    stem_ext = last.rsplit('.', 1)[1] if '.' in last else ''
    if 1 <= len(stem_ext) <= 5 and stem_ext.isalnum() and not stem_ext.isdigit():
        return 'asset'
    folder = rel.rsplit('/', 1)[0].lower() if '/' in rel else ''
    if ext in ('.bps', '.ups') and folder in ('', 'patches'):
        return 'dol'
    return None


def inside_mod(p):
    """Whether a path mod.json names stays inside the mod's folder: text, no drive, no leading
    separator, no ".." (runtime/mods/code_mods.cpp InsideMod has the same rule)."""
    if not isinstance(p, str) or not p or ':' in p or '\0' in p or p[0] in '/\\':
        return False
    return '..' not in p.replace('\\', '/').split('/')


class CodeMod:
    def __init__(self, folder):
        self.dir = os.path.abspath(folder)
        self.name = os.path.basename(self.dir.rstrip('/\\'))
        self.title = self.name
        self.releases = []        # game IDs it is for (empty: every release)
        self.dol = None           # replacement main.dol
        self.patches = []         # patch files for main.dol
        self.modules = []         # .rel/.rso replacements and patches: (path in the mod, file)
        self.gecko = []           # Gecko code files: (path, game ID it is for or None)
        self.hooks = []           # C++ hook files
        self.unsupported = []     # (path, why)
        self.asset_files = 0      # other files (replacement game files, mod.ini, ...)
        self._scan()

    # ------------------------------------------------------------ finding the parts
    def _scan(self):
        manifest = os.path.join(self.dir, 'mod.json')
        code = None
        if os.path.exists(manifest):
            with open(manifest, encoding='utf-8') as fp:
                m = json.load(fp)
            self.title = m.get('title', self.title)
            self.releases = [r.upper() for r in m.get('releases', [])]
            code = m.get('code')
        if code is not None:
            # mod.json names the code parts itself
            if code.get('dol'):
                self.dol = self._path(code['dol'])
            for p in code.get('patches', []):
                self._patch(self._path(p))
            for p in code.get('gecko', []):
                self._gecko(self._path(p))
            self.hooks += [self._path(p) for p in code.get('hooks', [])]
            self.modules += [(p, self._path(p)) for p in code.get('modules', [])]
            for p in [self.dol] + self.patches + [g for g, _ in self.gecko] + self.hooks + [f for _, f in self.modules]:
                if p and not os.path.exists(p):
                    sys.exit(f'{self.name}: mod.json names {os.path.relpath(p, self.dir)}, which is not there')
        for root, dirs, files in os.walk(self.dir):
            dirs.sort()
            rel_root = os.path.relpath(root, self.dir).replace('\\', '/')
            for f in sorted(files):
                path = os.path.join(root, f)
                low = f.lower()
                ext = os.path.splitext(low)[1]
                # the mod's own description, read-me and preview pictures aren't game files
                about = rel_root == '.' and (low in ('mod.ini', 'mod.json') or ext in DOC_EXTS)
                if code is not None:
                    if path not in self._named() and not about:
                        self.asset_files += 1
                    continue
                rel = f if rel_root == '.' else f'{rel_root}/{f}'
                if low == 'main.dol' and rel_root in ('.', 'sys'):
                    self.dol = path
                elif ext in PATCH_EXTS or ext == '.ppf':
                    kind = patch_kind(rel)
                    if kind == 'dol':
                        self.patches.append(path)
                    elif kind == 'module':
                        self.modules.append((rel, path))
                    elif kind == 'asset':
                        self.asset_files += 1      # the program applies it when the game loads the file
                    else:
                        self.unsupported.append((path, 'a patch for a disc image (.ppf)' if ext == '.ppf' else
                                                 'name it after the file it patches (e.g. main.dol.xdelta)'))
                elif ext in MODULE_EXTS:
                    self.modules.append((rel, path))   # also loaded by the game like any file
                elif rel_root == 'gecko' and ext in GECKO_EXTS or (rel_root == '.' and ext == '.gct'):
                    self._gecko(path)
                elif rel_root == 'hooks' and ext == '.cpp':
                    self.hooks.append(path)
                elif not about:
                    self.asset_files += 1

    def _path(self, p):
        if not inside_mod(p):
            sys.exit(f'{self.name}: mod.json names {p!r}, which is not a file inside the mod')
        return os.path.join(self.dir, *p.split('/'))

    def _named(self):
        return {self.dol, *self.patches, *[g for g, _ in self.gecko], *self.hooks, *[f for _, f in self.modules]}

    def _patch(self, path):
        """A patch mod.json names: one for main.dol, or a .rel/.rso's."""
        rel = os.path.relpath(path, self.dir).replace('\\', '/')
        if patch_kind(rel) == 'module':
            self.modules.append((rel, path))
        else:
            self.patches.append(path)

    def module_parts(self):
        """The .rel/.rso parts as (disc path relative to files/, 'file' or the patch's
        extension, file): rel/aaa.rel.bps -> ('rel/aaa.rel', '.bps', <path>)."""
        out = []
        for rel, path in self.modules:
            ext = os.path.splitext(rel.lower())[1]
            target, what = (rel[:-len(ext)], ext) if ext in PATCH_EXTS else (rel, 'file')
            for prefix in ('files/', 'patches/'):
                if target.lower().startswith(prefix):
                    target = target[len(prefix):]
            out.append((target, what, path))
        return out

    def _gecko(self, path):
        stem = os.path.splitext(os.path.basename(path))[0].upper()
        game_id = stem if len(stem) == 6 and stem.isalnum() else None   # Dolphin's <game ID>.ini
        self.gecko.append((path, game_id))

    # ------------------------------------------------------------ what it is
    def has_code(self):
        return bool(self.dol or self.patches or self.gecko or self.hooks or self.modules)

    def kind(self):
        """'asset', 'code' or 'hybrid' (the Mods tab's badges)."""
        if not self.has_code():
            return 'asset'
        return 'hybrid' if self.asset_files else 'code'

    def for_release(self, game_id):
        return not self.releases or game_id.upper() in self.releases

    def gecko_for(self, game_id):
        return [p for p, gid in self.gecko if gid is None or gid == game_id.upper()]

    def fingerprint(self):
        """SHA-1 over the code parts' names and contents: what the program checks to tell
        whether it was built with this mod as it is now."""
        # by the path inside the mod, '/'-separated, UTF-8 bytes: the program computes the
        # same (runtime/mods/code_mods.cpp)
        h = hashlib.sha1()
        rels = sorted((os.path.relpath(p, self.dir).replace('\\', '/').encode(), p) for p in self._named() if p)
        for rel, p in rels:
            h.update(rel + b'\0')
            with open(p, 'rb') as fp:
                h.update(fp.read())
        return h.hexdigest()


def main(argv):
    if not argv or '-h' in argv or '--help' in argv:
        print(__doc__)
        return 0
    for folder in argv:
        m = CodeMod(folder)
        print(f'{m.name}: {m.kind()} mod' + (f' (releases {", ".join(m.releases)})' if m.releases else ''))
        if m.dol:
            print(f'  replaces main.dol: {os.path.relpath(m.dol, m.dir)}')
        for p in m.patches:
            print(f'  patch: {os.path.relpath(p, m.dir)}')
        for p, gid in m.gecko:
            print(f'  Gecko codes: {os.path.relpath(p, m.dir)}' + (f' ({gid} only)' if gid else ''))
        for p in m.hooks:
            print(f'  C++ hooks: {os.path.relpath(p, m.dir)}')
        for target, what, p in m.module_parts():
            print(f'  module {target}: ' + ('replaced' if what == 'file' else f'patched ({what})')
                  + f' by {os.path.relpath(p, m.dir)}')
        for p, why in m.unsupported:
            print(f'  not used: {os.path.relpath(p, m.dir)}: {why}')
        if m.has_code():
            print(f'  fingerprint {m.fingerprint()}')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
