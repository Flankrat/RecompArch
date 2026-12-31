# SPDX-License-Identifier: GPL-3.0-or-later
"""Builds a PlayStation Vita program's own library (.dll/.so) on the player's PC: the program's code as C++, compiled.

  python tools/build_vita_game.py GAME OUT [--work FOLDER] [--llvm FOLDER] [--jobs N] [--missed FILE]

GAME is a .vpk (or a game's folder) whose program files aren't encrypted. tools/vita/recompile.py writes the C++, clang and lld (as for
the other consoles, tools/build_game_dll.py) make the library. The family (runtime/vita/vita_family.cpp) opens it; what the two are to
each other is runtime/vita/vita_library.h. The game's other files (what the program knows as app0:) go into the folder OUT.files.

--work: where the pieces go (default OUT.work); a second build with the same folder compiles only what changed.
--missed: places an earlier run went to that weren't compiled (tools/vita/recompile.py).
"""
import argparse
import filecmp
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(REPO, 'tools'))
import build_game_dll as dll  # noqa: E402


def _by_path(name, *path):
    """(other consoles have files of these names too, and Python keeps one module per name)"""
    import importlib.util
    spec = importlib.util.spec_from_file_location(name, os.path.join(REPO, *path))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


recompile = _by_path('vita_recompile', 'tools', 'vita', 'recompile.py')
container = sys.modules[recompile.open_package.__module__]

# No C library, as for the other consoles; runtime/vita/library/freestanding stands in for the few C++ headers that shared files name.
# A program may choose how numbers are rounded, so the compiler may not work them out by itself. Unwind tables: an instruction the
# processor refuses is left with an exception thrown by the family, through this code
FLAGS = ['-ffreestanding', '-nostdlibinc', '-nostdinc++', '-fno-math-errno', '-frounding-math', '-ffp-contract=off', '-fno-strict-aliasing',
         '-fasynchronous-unwind-tables', '-fno-stack-protector', '-fno-exceptions', '-fno-rtti', '-fno-threadsafe-statics', '-O2', '-std=c++20', '-w']
# (names Windows takes for devices, whatever stands behind a dot: as IsDevice in runtime/vita/kernel/vita_files.cpp)
DEVICE = re.compile('(con|prn|aux|nul|conin[$]|conout[$]|(com|lpt)[0-9\u00b9\u00b2\u00b3]) *([.]|$)', re.I)
MOST_FILES = 4 << 30        # bytes: more than any memory card's program of this kind


class BuildError(Exception):
    """str(e) is a sentence for the player"""


def source_of(path):
    """Which file this is: vita_library.h VitaLibrary::source"""
    if os.path.isdir(path):
        return 'folder'
    size, h = 0, 0xCBF29CE484222325
    # (by whole words of 8 bytes, the last one filled up with zeros: Python is slow at single bytes)
    with open(path, 'rb') as f:
        while data := f.read(1 << 20):
            size += len(data)
            for (word,) in _words(data + bytes(-len(data) % 8)):
                h = (h ^ word) * 0x100000001B3 & 0xFFFFFFFFFFFFFFFF
    return f'{size}-{h:016x}'


def _words(data):
    import struct
    return struct.iter_unpack('<Q', data)


def put(new, out):
    """Moves the files of the folder new to out, leaving those alone that are the same, so that they aren't compiled again"""
    os.makedirs(out, exist_ok=True)
    names = set(os.listdir(new))
    for name in set(os.listdir(out)) - names:
        os.remove(os.path.join(out, name))
    for name in names:
        a, b = os.path.join(new, name), os.path.join(out, name)
        if not os.path.exists(b) or not filecmp.cmp(a, b, shallow=False):
            shutil.copyfile(a, b)
    shutil.rmtree(new)


def put_files(game, out):
    """The game's own files but its programs, below the folder out, all or nothing. Names a PC can't have are left out"""
    new = out + '.new'
    try:
        _put_files(game, out, new, out + '.old')
    except OSError as e:
        raise BuildError(f"The game's own files can't be put on this computer: {e.strerror or e}") from None
    finally:
        shutil.rmtree(new, ignore_errors=True)


def _put_files(game, out, new, old):
    total = 0
    for folder in (new, old):
        if os.path.isdir(folder):
            shutil.rmtree(folder)
    os.makedirs(new)
    programs = set(game.programs())
    for name in sorted(game.names):
        path = game.path_of(name)
        parts = path.split('/')
        if name in programs or any(p in ('', '.', '..') or p[-1] in '. ' or DEVICE.match(p) or len(p.encode('utf-8', 'replace')) > 255 or any(ord(c) < 32 or c in '\\:*?"<>|' for c in p) for p in parts):
            continue
        data = game.read(name)
        total += len(data)
        if total > MOST_FILES:
            raise BuildError("The game's files are too large.")
        to = os.path.join(new, *parts)
        os.makedirs(os.path.dirname(to), exist_ok=True)
        with open(to, 'wb') as f:
            f.write(data)
    if os.path.isdir(out):
        os.replace(out, old)
    os.replace(new, out)
    shutil.rmtree(old, ignore_errors=True)


def compile_all(sources, objs, flags, llvm, jobs, say, progress):
    clang_cmd, clang = dll.tool(llvm, 'clang++')
    if not os.environ.get('RECOMP_LLVM_DRIVER') and not os.path.exists(clang):
        clang_cmd, clang = dll.tool(llvm, 'clang')
    os.makedirs(objs, exist_ok=True)
    signature, kept = hashlib.sha1('\n'.join([clang, *flags]).encode()).hexdigest(), os.path.join(objs, 'flags.sha1')
    try:
        with open(kept, encoding='ascii') as f:
            same = f.read() == signature
    except OSError:
        same = False
    obj_of = lambda src: os.path.join(objs, os.path.basename(src) + '.o')  # noqa: E731

    def one(src):
        obj = obj_of(src)
        # (glue.cpp's own memcpy must stay a loop; segments.S isn't C++)
        mine = [f for f in flags if not (src.endswith('.S') and f in ('-std=c++20', '-nostdinc++', '-fno-rtti', '-fno-threadsafe-statics'))]
        extra = ['-fno-builtin'] if os.path.basename(src) == 'glue.cpp' else []
        for _ in range(3):      # (a compiler that crashed, not an error in the code: tried again, as build_game_dll.py)
            r = subprocess.run([*clang_cmd, *mine, *extra, '-MD', '-MF', obj + '.d', '-c', src, '-o', obj], executable=clang, capture_output=True, text=True, errors='replace')
            if not dll.compiler_crashed(r.returncode, r.stderr):
                break
        return src, r.returncode, r.stderr

    # (what segments.S takes in isn't in its dependency file: always)
    todo = [s for s in sources if not same or s.endswith('.S') or dll.stale(s, obj_of(s), obj_of(s) + '.d')]
    todo.sort(key=lambda s: -os.path.getsize(s))    # (the largest first: none of them begins when the rest is done)
    say(f'compiling {len(todo)} of {len(sources)} files with {clang}')
    failed = []
    with ThreadPoolExecutor(max(1, jobs)) as pool:
        for done, (src, code, text) in enumerate(pool.map(one, todo), 1):
            if code:
                failed.append(f'{src}:\n{text[:3000]}')
            progress(done, len(todo))
    if failed:
        say('\n'.join(failed[:3]))
        raise BuildError(f"{len(failed)} files of the game's code failed to compile (see the log)")
    with open(kept, 'w', encoding='ascii') as f:
        f.write(signature)
    return [obj_of(s) for s in sources]


def link(objects, objs, out, target, llvm, say):
    rsp = os.path.join(objs, 'link.rsp')
    with open(rsp, 'w', encoding='utf-8') as f:
        f.write('\n'.join('"' + os.path.abspath(o).replace('\\', '/') + '"' for o in objects))
    if target == 'windows':
        cmd, linker = dll.tool(llvm, 'lld-link')
        cmd += ['/dll', '/noentry', '/nodefaultlib', '/noimplib', '@' + os.path.abspath(rsp)]
    else:
        cmd, linker = dll.tool(llvm, 'ld.lld')
        # (--eh-frame-hdr: without that table nobody finds the unwind tables; clang would ask for it, lld alone doesn't)
        cmd += ['-shared', '-z', 'defs', '-z', 'now', '--eh-frame-hdr', *dll.LINK[target], '@' + os.path.abspath(rsp)]
    r = dll.run_linker(cmd, linker, out + '.tmp')
    if r.returncode:
        say(f'link failed:\n{(r.stdout + r.stderr)[:4000]}')
        raise BuildError("Putting the game's code together failed (see the log)")
    dll.install(out + '.tmp', out)


def segments_s(segments, folder, target):
    """The program as it lies in memory, for the assembler: the bytes of each segment's file under vita_segment_<n>"""
    lines = ['.section .rdata,"dr"' if target == 'windows' else '.section .rodata,"a",@progbits']
    for n, s in enumerate(segments):
        path = os.path.abspath(os.path.join(folder, s['file'])).replace('\\', '/').replace('"', '\\"')
        lines += ['.balign 16', f'.globl vita_segment_{n}', f'vita_segment_{n}:', f'.incbin "{path}"', '.byte 0']
    if target != 'windows':
        lines = [*(f'.hidden vita_segment_{n}' for n in range(len(segments))), *lines, '.section .note.GNU-stack,"",@progbits']
    return '\n'.join(lines) + '\n'


def build(path, out, work, llvm, jobs, missed=None, say=lambda text: print(text, flush=True), progress=None, stamp=''):
    """path: the game's file. progress(step, done, total): "recompile", "compile" or "link". missed: the list's file. stamp: for the hub,
    which asks a library what it was built from and by which version (its recomp_rom_stamp)"""
    progress = progress or (lambda step, done, total: None)
    out, work = os.path.abspath(out), os.path.abspath(work)
    target = dll.own_target()
    if not target:
        raise BuildError("PlayStation Vita games can't be built on this kind of computer yet.")
    code, fresh = os.path.join(work, 'code'), os.path.join(work, 'fresh')
    if os.path.isdir(fresh):
        shutil.rmtree(fresh)
    os.makedirs(os.path.dirname(out), exist_ok=True)
    progress('recompile', 0, 1)
    try:
        games = container.find_games(path)
        try:
            if len(games) > 1:
                raise BuildError(f'There are {len(games)} games in this file. Choose a file with one game.')
            game = games[0].check()
            if game.state == container.PROTECTED:
                raise BuildError('This game is encrypted. RecompArch plays PlayStation Vita homebrew (.vpk) that is not encrypted.')
            if game.state != container.READY:
                raise BuildError(f"This file can't be used: {game.problem}")
            result = recompile.recompile(game.package, fresh, recompile.read_missed(missed) if missed else (), embed=True)
            put_files(game, out + '.files')
        finally:
            games[0].files.close()
    except container.Refused as e:
        raise BuildError(str(e)) from None
    except container.BadFile as e:
        raise BuildError(f"This file can't be used: {e}") from None
    say(f'{result["functions"]} functions, {result["instructions"]} instructions, {result["reachedBytes"]} of {result["codeBytes"]} bytes reached; '
        f'{len(result["systemFunctions"])} system functions')
    made = os.path.join(fresh, 'code')
    with open(os.path.join(made, 'source.cpp'), 'w', encoding='ascii', newline='\n') as f:
        f.write(f'extern const char g_vitaSource[] = "{source_of(path)}";\n'
                '#ifdef _WIN32\n#define EXPORT __declspec(dllexport)\n#else\n#define EXPORT __attribute__((visibility("default")))\n#endif\n'
                f'extern "C" EXPORT const char recomp_rom_stamp[] = {json.dumps(stamp)};\n')
    memory = os.path.join(work, 'memory')
    with open(os.path.join(made, 'segments.S'), 'w', encoding='utf-8', newline='\n') as f:
        f.write(segments_s([s for m in result['modules'] for s in m['segments']], memory, target))
    put(os.path.join(fresh, 'memory'), memory)
    put(made, code)
    shutil.rmtree(fresh)

    runtime = os.path.join(REPO, 'runtime')
    flags = [*FLAGS, *dll.TARGET[target], '-I' + os.path.join(runtime, 'vita', 'library', 'freestanding'), '-I' + runtime, '-I' + code]
    if os.environ.get('RECOMP_CLANG_RESOURCE_DIR'):
        flags += ['-resource-dir', os.environ['RECOMP_CLANG_RESOURCE_DIR']]
    sources = [os.path.join(code, n) for n in sorted(os.listdir(code)) if n.endswith(('.cpp', '.S'))]
    sources += [os.path.join(runtime, 'vita', 'library', 'glue.cpp'), os.path.join(runtime, 'arm', 'arm_vfp.cpp')]
    objs = os.path.join(work, 'objs')
    objects = compile_all(sources, objs, flags, llvm, jobs, say, lambda done, total: progress('compile', done, total))
    progress('link', 0, 1)
    link(objects, objs, out, target, llvm, say)
    progress('link', 1, 1)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('game')
    ap.add_argument('out')
    ap.add_argument('--work')
    ap.add_argument('--llvm', help='the folder with clang and lld (default: as tools/build_game_dll.py finds it)')
    ap.add_argument('--jobs', type=int, default=max(1, min(4, (os.cpu_count() or 2) // 2)))
    ap.add_argument('--missed', metavar='FILE')
    a = ap.parse_args()
    start = time.time()
    try:
        build(a.game, a.out, a.work or a.out + '.work', dll.find_llvm(a.llvm), a.jobs, a.missed)
    except (BuildError, OSError) as e:
        sys.exit(f'build_vita_game: {e}')
    print(f'built {a.out} in {time.time() - start:.0f} s')


if __name__ == '__main__':
    main()
