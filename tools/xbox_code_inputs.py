#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""What one Xbox / Xbox 360 game's library was built from, so that an update of the program only
rebuilds the games it changes (tools/build_xbox_code.py uses it; no command of its own).

The build kit's stamp (cores/kit_stamp.txt) is one hash over the whole kit: another stamp says that
something in the kit changed, not that it reaches this game. A GameCube/Wii game answers that by
making its code again and comparing (tools/build_game_code.py --check). Here the answer comes from a
record the last finished build left in the game's work folder (recomparch-inputs.json):

  files      every file of the kit (and of the system, on Linux) the build read, with its SHA-256.
             Ninja knows them exactly: the compiler told it each header it opened (ninja -t deps),
             its build graph names the libraries linked (ninja -t inputs) and the CMake files (-t query)
  names      the file names in the folders searched for headers and sources: a new header there can
             take the place of the one a file included before, which no old list would show
  toolchain  the compiler, the linker and the C / C++ libraries linked by name
  source     what the game's code was made from: the code generator and the game's executable
  generated  the generated code itself. A changed generator doesn't mean changed code: the code is
             made again and compared
  configure  the CMake command (its flags, folders and options)
  library    the finished library, so the record can't vouch for another one

All the same: the library is what a rebuild would make. Anything different, missing or unreadable:
the game is built again.

The record also makes the rebuild itself safe. Ninja compares file TIMES, and an update's files carry
the time they were packaged: with a game built after that, a changed header looks older than the
objects made from the old one, and Ninja would keep them. before_build() compares contents and removes
exactly the outdated objects.
"""
import hashlib
import json
import os
import shutil
import subprocess

VERSION = 1
RECORD = 'recomparch-inputs.json'


def file_hash(path):
    """A file's SHA-256 ('' when it can't be read)."""
    h = hashlib.sha256()
    try:
        with open(path, 'rb') as f:
            for block in iter(lambda: f.read(1 << 20), b''):
                h.update(block)
    except OSError:
        return ''
    return h.hexdigest()


def files_hash(paths):
    """One SHA-256 over several files, by name and content. None when one can't be read."""
    h = hashlib.sha256()
    for p in sorted(paths):
        one = file_hash(p)
        if not one:
            return None
        h.update(f'{os.path.basename(p)}\0{one}\0'.encode('utf-8'))
    return h.hexdigest()


def tree_files(folder, skip=()):
    """Every file under folder (absolute paths), without folders named in skip and Python's caches."""
    out = []
    for d, dirs, files in os.walk(folder):
        dirs[:] = [x for x in dirs if x not in skip and x != '__pycache__']
        out += [os.path.join(d, f) for f in files]
    return out


class Inputs:
    """One game's build. root: the kit's folder; work: the game's work folder; bld: CMake's build folder in
    it; gen_dir: the generated code; out: the finished library; own_files: files always recorded (the
    recipe's: CMake reads them without telling Ninja); toolchain, source_files: see the top (source: a
    ready-made hash instead); name_roots: [(folder, folder names to leave out, endings to count or () for all)] for
    `names`; kit: the kit's stamp; cmake_file: the core's CMakeLists.txt,
    which has to be among the CMake files Ninja names (else its answer isn't understood); generated_skip: names in gen_dir that aren't code (the generator's own notes); install: the
    installed game's folder, whose files `source` covers."""

    def __init__(self, *, root, work, bld, gen_dir, out, ninja, env, configure, kit, own_files, toolchain,
                 name_roots, install, cmake_file, source=None, source_files=(), generated_skip=()):
        self.root, self.work, self.bld = (os.path.abspath(p) for p in (root, work, bld))
        self.gen_dir, self.out, self.install = (os.path.abspath(p) for p in (gen_dir, out, install))
        self.ninja, self.env, self.configure, self.kit = ninja, env, list(configure), kit
        self.own_files, self.name_roots, self.generated_skip = list(own_files), name_roots, set(generated_skip)
        self.cmake_file = os.path.abspath(cmake_file)
        self.path = os.path.join(self.work, RECORD)
        self.toolchain = files_hash(toolchain) or ''
        self.source = source if source is not None else files_hash(source_files) or ''

    # ---- the record's file
    def load(self):
        try:
            with open(self.path, encoding='utf-8') as f:
                r = json.load(f)
        except (OSError, ValueError):
            return None
        return r if isinstance(r, dict) and r.get('version') == VERSION else None

    def save(self, record):
        tmp = self.path + '.tmp'
        with open(tmp, 'w', encoding='utf-8', newline='\n') as f:
            json.dump(record, f, indent=0, sort_keys=True)
        os.replace(tmp, self.path)

    # ---- paths: kit files by their place in the kit, others by their full path
    @staticmethod
    def _inside(path, folder):
        p, d = os.path.normcase(path), os.path.normcase(folder)
        return p == d or p.startswith(d.rstrip(os.sep) + os.sep)

    def key(self, path):
        return 'kit:' + os.path.relpath(path, self.root).replace('\\', '/') if self._inside(path, self.root) else path

    def real(self, key):
        return os.path.join(self.root, *key[4:].split('/')) if key.startswith('kit:') else key

    def _ours(self, path):
        """Made by the build, or the installed game (`source` has it): not an input to record here."""
        return self._inside(path, self.work) or self._inside(path, self.install)

    # ---- asking Ninja
    def _ninja(self, *args):
        """Ninja's answer as lines, or None (an older Ninja without that tool, no build there)."""
        try:
            r = subprocess.run([self.ninja, '-C', self.bld, '-t', *args], capture_output=True, text=True,
                               encoding='utf-8', errors='replace', env=self.env)
        except OSError:
            return None
        return r.stdout.splitlines() if r.returncode == 0 else None

    def _abs(self, path):
        return os.path.normpath(os.path.join(self.bld, path.replace('/', os.sep)))

    def deps(self):
        """{output: [every file it was made from]} (absolute paths) as the compiler reported them."""
        lines = self._ninja('deps')
        if lines is None:
            return None
        out, cur = {}, None
        for ln in lines:
            if ln.startswith(' '):
                if cur is not None and ln.strip():
                    cur.append(self._abs(ln.strip()))
            elif ': #deps ' in ln:
                cur = out.setdefault(self._abs(ln.split(': #deps ')[0]), [])
        return out

    def graph_inputs(self, target):
        """The files the build graph names for a target (libraries, sources). Not CMake's own files, which
        `-t inputs` leaves out: cmake_files."""
        lines = self._ninja('inputs', target)
        if lines is None:
            return None
        return [p for p in (self._abs(ln.strip()) for ln in lines if ln.strip()) if os.path.isfile(p)]

    def cmake_files(self):
        """What CMake read to write the build graph (it lists it as build.ninja's inputs): its own modules,
        the CMakeLists.txt, *.cmake and templates of the core and the toolkit. None when it isn't there."""
        lines = self._ninja('query', 'build.ninja')
        if lines is None:
            return None
        files, inside = set(), False
        for ln in lines:
            if ln.startswith('  input:') or ln.startswith('  outputs:'):
                inside = ln.startswith('  input:')
            elif inside and ln.strip():
                files.add(self._abs(ln.strip().lstrip('|').strip()))
        files = {p for p in files if os.path.isfile(p)}
        known = os.path.normcase(self.cmake_file)
        return files if any(os.path.normcase(p) == known for p in files) else None

    # ---- the parts
    def names(self):
        h = hashlib.sha256()
        for folder, skip, ends in self.name_roots:
            for rel in sorted(os.path.relpath(p, folder).replace('\\', '/') for p in tree_files(folder, skip)
                              if not ends or p.endswith(ends)):
                h.update(rel.encode('utf-8') + b'\0')
            h.update(b'\1')
        return h.hexdigest()

    def generated(self):
        return {os.path.relpath(p, self.gen_dir).replace('\\', '/'): file_hash(p)
                for p in tree_files(self.gen_dir) if os.path.basename(p) not in self.generated_skip}

    def _head(self, **more):
        return dict(version=VERSION, kit=self.kit, configure=self.configure, toolchain=self.toolchain,
                    source=self.source, names=self.names(), **more)

    # ---- after a build that worked
    def record(self):
        """Writes what the finished library was built from. False when Ninja can't say (the game is then
        simply built again after the next update)."""
        deps, graph, cmake = self.deps(), self.graph_inputs('all'), self.cmake_files()
        if not deps or graph is None or not cmake or not self.toolchain or not self.source:
            return False
        paths = {p for ps in deps.values() for p in ps} | set(graph) | cmake | set(self.own_files)
        # (ReXGlue's codegen names the folder of a recipe's hooks: the files in it)
        for folder in [p for p in paths if os.path.isdir(p)]:
            paths.remove(folder)
            paths.update(tree_files(folder))
        files = {self.key(p): file_hash(p) for p in paths if not self._ours(p)}
        generated = self.generated()
        library = file_hash(self.out)
        if not library or not generated or not all(files.values()):
            return False
        self.save(self._head(complete=True, files=files, cmake=sorted(self.key(p) for p in cmake if not self._ours(p)),
                             generated=generated, library=library))
        return True

    # ---- after an update
    def changed_files(self, record):
        return [k for k, v in record['files'].items() if file_hash(self.real(k)) != v]

    def _objects_of(self, paths):
        """The outputs made from any of these files (absolute paths)."""
        want = {os.path.normcase(p) for p in paths}
        return [o for o, ds in (self.deps() or {}).items() if any(os.path.normcase(d) in want for d in ds)]

    def check(self, regenerate):
        """(whether the library is what this kit would build, how many files a rebuild compiles at least,
        why). regenerate(): makes the game's code again in place, True when it worked; asked only when the
        generator changed and nothing else did."""
        r = self.load()
        every = max(1, len(self.deps() or {}))
        if not r or not r.get('complete'):
            return False, every, 'nothing says what it was built from'
        if file_hash(self.out) != r['library']:
            return False, every, 'the library is not the one built here'
        if r['configure'] != self.configure:
            return False, every, 'the build is set up another way'
        if not self.toolchain or r['toolchain'] != self.toolchain:
            return False, every, 'the compiler or its libraries changed'
        if r['names'] != self.names():
            return False, every, 'source files came or went'
        changed = self.changed_files(r)
        if changed:
            n = len(self._objects_of([self.real(k) for k in changed]))
            return False, max(1, n), f'{len(changed)} changed, {sorted(changed)[0]} first'
        if not self.source:
            return False, every, "the game's executable or the code generator can't be read"
        if r['source'] != self.source and not regenerate():
            return False, every, "the game's code couldn't be made again"
        now = self.generated()
        if now != r['generated']:
            differ = {k for k in set(now) | set(r['generated']) if now.get(k) != r['generated'].get(k)}
            n = len(self._objects_of([os.path.join(self.gen_dir, *k.split('/')) for k in differ]))
            return False, max(1, n), f'{len(differ)} files of the generated code changed'
        r['source'], r['kit'] = self.source, self.kit
        self.save(r)
        return True, 0, 'everything it was built from is the same'

    # ---- before a build
    def before_build(self, forget_generated, forget_setup):
        """Readies the build folder: what an earlier build left there and this kit would make differently
        goes, the rest stays. forget_generated() makes the code generator run again, forget_setup() CMake's
        configure step; both are done before the record says the folder belongs to this kit, so a build
        stopped in between does them again."""
        r = self.load()
        if os.path.isdir(self.bld):
            why = ''
            if not r:
                why = 'nothing says what it was built from'
            elif not r.get('complete') and r.get('kit') != self.kit:
                why = 'a build with another version of the program was stopped there'
            elif r['toolchain'] != self.toolchain:
                why = 'the compiler or its libraries changed'
            elif r['names'] != self.names():
                why = 'source files came or went'
            if why:
                print(f'build_xbox_code: {self.bld}: {why}: building afresh', flush=True)
                shutil.rmtree(self.bld, ignore_errors=True)
                r = None
            else:
                changed = self.changed_files(r)
                # (the same generator, but not the code it made: a --check of another version made that,
                # and the player went back to this one)
                if r['source'] != self.source or (r.get('complete') and r['generated'] != self.generated()):
                    forget_generated()
                # (a recipe too: CMake reads it with file(READ), which Ninja doesn't know of)
                if set(changed) & (set(r.get('cmake', ())) | {self.key(p) for p in self.own_files}):
                    forget_setup()
                stale = self._objects_of([self.real(k) for k in changed])
                for o in stale:
                    if self._inside(o, self.work) and os.path.isfile(o):
                        os.remove(o)
                if changed:
                    print(f'build_xbox_code: {len(changed)} files this game is built from changed: {len(stale)} '
                          'compiled files are made again', flush=True)
        # what stands in the folder now goes with this kit; until the build ends, only that is known
        # (a stopped build goes on with the same kit, and starts afresh with another one)
        files = {k: file_hash(self.real(k)) for k in (r or {}).get('files', {})}
        self.save(self._head(complete=False, files=files, cmake=(r or {}).get('cmake', []), generated={}, library=''))
