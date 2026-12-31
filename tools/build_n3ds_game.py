# SPDX-License-Identifier: GPL-3.0-or-later
"""Builds a Nintendo 3DS program's own library (.dll/.so) on the player's PC: the program's code as C++, compiled.

  python tools/build_n3ds_game.py GAME OUT [--work FOLDER] [--llvm FOLDER] [--jobs N] [--missed FILE]

GAME is a .3dsx, or a .cxi/.3ds that is readable (not encrypted). Steps: tools/n3ds/unpack.py takes the file
apart, tools/n3ds/recompile.py writes the C++, clang and lld (as for the other consoles,
tools/build_game_dll.py) make the library. The family (runtime/n3ds/n3ds_family.cpp) opens it; what the two are to
each other is runtime/n3ds/n3ds_library.h.

--work: where the pieces go (default OUT.work); a second build with the same folder compiles only what changed.
--missed: places an earlier run went to that weren't compiled (tools/n3ds/recompile.py).
Only the main program is compiled. Code modules (.cro) run in the interpreter.
"""
import argparse
import filecmp
import hashlib
import json
import os
import shutil
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(REPO, 'tools'))
import build_game_dll as dll  # noqa: E402
from n3ds import recompile, unpack  # noqa: E402

# No C library, as for the other consoles; runtime/n3ds/library/freestanding stands in for the few C++ headers that
# shared files name. A 3DS thread rounds towards zero, so the compiler may not work numbers out by itself. Unwind
# tables: an instruction nobody compiled is left with an exception thrown by the family, through this code
FLAGS = ['-ffreestanding', '-nostdlibinc', '-fno-math-errno', '-frounding-math', '-ffp-contract=off', '-fno-strict-aliasing',
         '-fasynchronous-unwind-tables', '-fno-stack-protector', '-fno-exceptions', '-fno-rtti', '-O2', '-std=c++20', '-w']


class BuildError(Exception):
    """str(e) is a sentence for the player"""


def source_hash(folder, info):
    """Which program this is: n3ds_library.h N3dsLibrary::source"""
    h = hashlib.sha256()
    for part in ('text', 'readOnly', 'data'):
        with open(os.path.join(folder, info[part]['file']), 'rb') as f:
            h.update(f.read())
    return h.hexdigest()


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


def compile_all(sources, objs, flags, clang_cmd, clang, jobs, say, progress=lambda done, total: None):
    os.makedirs(objs, exist_ok=True)
    sig = hashlib.sha1('\n'.join([clang] + flags).encode()).hexdigest()
    sig_file = os.path.join(objs, 'flags.sha1')
    try:
        with open(sig_file, encoding='ascii') as f:
            same = f.read() == sig
    except OSError:
        same = False

    def obj_of(src):
        return os.path.join(objs, os.path.basename(src) + '.o')

    def one(src):
        obj = obj_of(src)
        # (glue.cpp's own memcpy must stay a loop)
        extra = ['-fno-builtin'] if os.path.basename(src) == 'glue.cpp' else []
        for _ in range(3):      # (a compiler that crashed, not an error in the code: tried again, as build_game_dll.py)
            r = subprocess.run([*clang_cmd, *flags, *extra, '-MD', '-MF', obj + '.d', '-c', src, '-o', obj], executable=clang, capture_output=True, text=True)
            if not dll.compiler_crashed(r.returncode, r.stderr):
                break
        return src, r.returncode, r.stderr

    todo = [s for s in sources if not same or dll.stale(s, obj_of(s), obj_of(s) + '.d')]
    todo.sort(key=lambda s: -os.path.getsize(s))    # (the largest first: none of them begins when the rest is done)
    say(f'compiling {len(todo)} of {len(sources)} files with {clang}')
    failed = []
    with ThreadPoolExecutor(jobs) as pool:
        for done, (src, code, text) in enumerate(pool.map(one, todo), 1):
            if code:
                failed.append(f'{src}:\n{text[:3000]}')
            progress(done, len(todo))
    if failed:
        raise BuildError(f'{len(failed)} files failed to compile\n' + '\n'.join(failed[:3]))
    with open(sig_file, 'w', encoding='ascii') as f:
        f.write(sig)
    return [obj_of(s) for s in sources]


def link(objects, objs, out, target, llvm):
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
    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
    r = dll.run_linker(cmd, linker, out + '.tmp')
    if r.returncode:
        raise BuildError(f'link failed:\n{(r.stdout + r.stderr)[:4000]}')
    dll.install(out + '.tmp', out)


def build(rom, out, work, llvm, jobs, missed=None, say=print, progress=None, stamp=''):
    """rom: the program's file, as bytes or from unpack.opened. progress(step, done, total): "recompile", "compile" or "link". stamp: for the
    hub, which asks a library what it was built from and by which version (its recomp_rom_stamp)"""
    progress = progress or (lambda step, done, total: None)
    pieces, code, fresh = (os.path.join(work, n) for n in ('pieces', 'code', 'fresh'))
    for folder in (pieces, fresh):
        if os.path.isdir(folder):
            shutil.rmtree(folder)
    progress('recompile', 0, 1)
    info = unpack.write(unpack.take_apart(rom), pieces)
    description, others = None, 0
    for m in info['modules']:
        if m['name'].lower().endswith('.crs'):
            with open(os.path.join(pieces, m['file']), 'rb') as f:
                description = recompile.modules.read(f.read(), main_program=True)
        else:
            others += 1
    if others:
        say(f'{others} code modules stay in the interpreter')
    os.makedirs(fresh)
    _, report = recompile.recompile_main(pieces, info, fresh, description, (missed or {}).get(0, ()))
    say(f'main program: {report.functions} functions')
    with open(os.path.join(fresh, 'source.cpp'), 'w', encoding='ascii', newline='\n') as f:
        f.write(f'extern const char g_n3dsSource[] = "{source_hash(pieces, info)}";\n'
                '#ifdef _WIN32\n#define EXPORT __declspec(dllexport)\n#else\n#define EXPORT __attribute__((visibility("default")))\n#endif\n'
                f'extern "C" EXPORT const char recomp_rom_stamp[] = {json.dumps(stamp)};\n')
    put(fresh, code)

    runtime = os.path.join(REPO, 'runtime')
    target = dll.own_target()
    clang_cmd, clang = dll.tool(llvm, 'clang++')
    if not os.path.exists(clang):
        clang_cmd, clang = dll.tool(llvm, 'clang')
    flags = FLAGS + dll.TARGET[target] + ['-I' + os.path.join(runtime, 'n3ds', 'library', 'freestanding'), '-I' + runtime, '-I' + code]
    sources = [os.path.join(code, n) for n in sorted(os.listdir(code)) if n.endswith('.cpp')]
    sources += [os.path.join(runtime, 'n3ds', 'library', 'glue.cpp'), os.path.join(runtime, 'arm', 'arm_vfp.cpp')]
    objs = os.path.join(work, 'objs')
    objects = compile_all(sources, objs, flags, clang_cmd, clang, jobs, say, lambda done, total: progress('compile', done, total))
    progress('link', 0, 1)
    link(objects, objs, out, target, llvm)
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
        with unpack.opened(a.game) as rom:
            build(rom, a.out, a.work or a.out + '.work', dll.find_llvm(a.llvm), a.jobs,
                  recompile.read_missed(a.missed) if a.missed else None, lambda text: print(text, flush=True))
    except (BuildError, OSError) as e:
        sys.exit(f'build_n3ds_game: {e}')
    print(f'built {a.out} in {time.time() - start:.0f} s')


if __name__ == '__main__':
    main()
