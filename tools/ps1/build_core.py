#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Compiles the PlayStation core (Beetle PSX as tools/ps1/fetch_core.py fetches it, and runtime/ps1) into object files.

  objects(compiler, out)      the list of object files, made anew only where a source changed; compiler: a command
                              as a list, e.g. ['clang']
  python tools/ps1/build_core.py OUTDIR [--cc clang] [--cache DIR]

For tests and trials. The program builds the same files with cmake/beetle-psx.cmake.
"""
import argparse
import concurrent.futures
import hashlib
import os
import platform
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
RUNTIME = os.path.join(REPO, 'runtime')
sys.path.insert(0, HERE)
import fetch_core  # noqa: E402

FLAGS = ['-x', 'c', '-O2',
         '-DRECOMPARCH_PS1', '-DWANT_32BPP', '-DNEED_CD', '-DWANT_THREADING', '-DHAVE_THREADS', '-D__LIBRETRO__', '-DNDEBUG',
         '-D_GNU_SOURCE', '-DMEDNAFEN_VERSION_NUMERIC=9386',
         # what newer compilers refuse anyway, so that every compiler finds it (not with -w, which hides these too; the
         # core's other warnings are its authors' business and only shown with an error)
         '-Werror=incompatible-pointer-types', '-Werror=int-conversion', '-Werror=implicit-function-declaration']
# clang with Microsoft's headers wants to be told of instructions that these files only use after asking the processor
# (elsewhere they carry their own marks); no compiler uses them by itself
ON_WINDOWS = {'encoding_crc32.c': ['-mpclmul'], 'rthreads.c': ['-mwaitpkg', '-mmwaitx']}
OWN = ['ps1_machine.c', 'ps1_settings.c', 'ps1_system.c', 'ps1_cards.c', 'ps1_disc.c', 'ps1_reader.c', 'ps1_play.c']


def include_flags(core):
    return [f'-I{d}' for d in (core, os.path.join(core, 'mednafen'), os.path.join(core, 'mednafen', 'include'),
                               os.path.join(core, 'libretro-common', 'include'), os.path.join(RUNTIME, 'ps1'),
                               os.path.join(RUNTIME, 'mips'))] + ['-idirafter', os.path.join(RUNTIME, 'ps1', 'windows')]


def file_flags(source):
    if os.name == 'nt' and platform.machine().lower() in ('amd64', 'x86_64'):
        return ON_WINDOWS.get(os.path.basename(source), [])
    return []


def objects(compiler, out, cache=None):
    core = fetch_core.fetch(os.path.abspath(cache or fetch_core.default_cache()))
    with open(os.path.join(fetch_core.HERE, 'sources.txt'), encoding='utf-8') as f:
        sources = [os.path.join(core, *line.split('/')) for line in f.read().split('\n') if line and line[0] != '#']
    sources += [os.path.join(RUNTIME, 'ps1', n) for n in OWN]
    os.makedirs(out, exist_ok=True)
    # what decides an object besides its source: the compiler, the flags and the core's own headers (the core's folder name
    # holds its commit and a hash of the patches and file lists); our headers only for the files that include them
    def headers(state, *folders):
        for folder in folders:
            for name in sorted(os.listdir(os.path.join(RUNTIME, folder))):
                if name.endswith('.h'):
                    with open(os.path.join(RUNTIME, folder, name), 'rb') as f:
                        state.update(f.read())
        return state
    state = headers(hashlib.sha256(repr((compiler, FLAGS, ON_WINDOWS, os.name, os.path.basename(core))).encode()), os.path.join('ps1', 'windows'))
    with_ours = headers(state.copy(), 'ps1', 'mips').hexdigest()[:12]
    state = state.hexdigest()[:12]

    failed = []

    def one(source):
        with open(source, 'rb') as f:
            text = f.read()
        key = hashlib.sha256(text).hexdigest()[:12] + '.' + (with_ours if b'#include "ps1_' in text else state)
        o = os.path.join(out, f'{os.path.basename(os.path.dirname(source))}_{os.path.basename(source)[:-2]}.{key}.o')
        if not os.path.isfile(o):
            r = subprocess.run([*compiler, *FLAGS, *file_flags(source), *include_flags(core), '-c', source, '-o', o + '.tmp'], capture_output=True, text=True)
            if r.returncode:
                at = max(r.stderr.find('error:') - 300, 0)
                failed.append(f'{source}\n{r.stderr[at:at + 1500]}')
                return None
            os.replace(o + '.tmp', o)
        return o
    with concurrent.futures.ThreadPoolExecutor(max(1, min(4, (os.cpu_count() or 2) - 1))) as pool:
        made = list(pool.map(one, sources))
    if failed:
        raise RuntimeError(f'{len(failed)} files don\'t compile\n' + '\n'.join(failed))
    return made


if __name__ == '__main__':
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('out')
    ap.add_argument('--cc', default='clang')
    ap.add_argument('--cache')
    a = ap.parse_args()
    print(len(objects([a.cc], a.out, a.cache)), 'object files in', a.out)
