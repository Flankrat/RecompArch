#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Builds the lifter program recomparch-lift (tools/blood/, written in Blood), which does the slow part of the
consoles' lifters (tools/blood_run.py). Its compiler is one fixed release, checked by its SHA-256 and kept in the
toolchain cache, as the LLVM of tools/fetch_toolchain.py is; it links with that LLVM.

  python tools/build_lifter.py                          for this system: tools/blood/recomparch-lift[.exe]
  python tools/build_lifter.py --platform android --ndk <NDK> --out <folder>/librecomparch_lift.so
  python tools/build_lifter.py --test                   also compares it with the Python lifters (tools/blood/test_same*.py)
  options: --cache <folder> (default: tools/fetch_toolchain.py's), --out <file>

A program that is newer than its sources and made by the same compiler is kept. Without the program everything
still works: the Python lifters do the same work, slower. So a development build doesn't need it, but
tools/stage_build_kit.py builds it into every package (RECOMP_WITHOUT_BLOOD=1: a package without it).

A new Blood: change BLOOD_VERSION and ARCHIVES (the release's SHA256SUMS.txt), run with --test on every system, and
build games with RECOMP_BLOOD=check, which compares every function with the Python lifters' (docs/blood.md).
"""
import argparse
import glob
import hashlib
import os
import shutil
import subprocess
import sys
import tarfile
import tempfile
import zipfile

import blood_run
import fetch_toolchain

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
SOURCE = os.path.join(HERE, 'blood')
BLOOD_VERSION = '0.0.28'
_RELEASE = f'https://github.com/anomalyco/blood/releases/download/v{BLOOD_VERSION}/blood-{BLOOD_VERSION}-'
ARCHIVES = {   # the system it runs on: (url, SHA-256)
    'windows': (_RELEASE + 'windows-x86_64.zip', '096ab95093b94792736121437f43f5eed7a240d14030196c126db79dd1f6aa0b'),
    'linux': (_RELEASE + 'linux-x86_64.tar.gz', '6722f48ec0407017595c0539682077132385607710f1657e3766884a6483365b'),
    'macos': (_RELEASE + 'macos-arm64.tar.gz', '67037f4b13d6e8eacfd9f320dac2a02f9f6fe393263bed06d02ba281db2d9ee1'),
}
LICENCES = {'blood-LICENSE.txt': 'LICENSE', 'blood-THIRD-PARTY-NOTICES.txt': 'THIRD-PARTY-NOTICES.md',
            'blood-UNICODE-LICENSE.txt': 'UNICODE-LICENSE.txt'}
ANDROID_TARGET = 'aarch64-unknown-linux-android28'
# the Python files whose work the program does, or that say what it works on. It holds their hashes and isn't used once one changed
# (tools/blood_run.py)
REFERENCES = ('analyze.py', 'blood_*.py', 'cafe_recomp.py', 'code_shape.py', 'coverage.py', 'dol.py', 'native_layers.py', 'nds_recomp.py', 'ppc.py',
              'ppc_isa.py', 'recomp.py',
              'saturn_sh2.py', 'sdk_find.py', 'sdk_libs.py', 'arm/*.py', 'dreamcast/program.py', 'gameboy/gba_recomp.py',
              'mips/*.py', 'ps3/ppu*.py', 'superh/*.py',
              '../runtime/ps3/ppu/ppu_isa.inc')     # (the table that ps3/ppu_isa.py reads)
MADE_FOR = os.path.join(SOURCE, 'made_for.blood')     # (written here for every build, not kept in the repository)


def read(path):
    """A small text file; '' when there is none."""
    if not os.path.isfile(path):
        return ''
    with open(path, encoding='utf-8') as f:
        return f.read()


def compiler(cache):
    """The unpacked Blood release for this system, fetched once."""
    system = fetch_toolchain.host_platform()
    url, want = ARCHIVES[system]
    folder = os.path.join(os.path.abspath(cache), f'blood-{BLOOD_VERSION}-{system}')
    mark = os.path.join(folder, fetch_toolchain.DEV_MARK)
    if read(mark).strip() == want:
        return folder
    archive = fetch_toolchain.fetch(url, want, cache)
    if os.path.exists(folder):
        sys.exit(f'build_lifter: {folder} is not a complete copy: move it away and run again')
    part = folder + '.part'
    if os.path.exists(part):
        sys.exit(f'build_lifter: {part} is left from an interrupted run: move it away and run again')
    if archive.endswith('.zip'):
        with zipfile.ZipFile(archive) as z:
            z.extractall(part)
    else:
        with tarfile.open(archive) as t:
            t.extractall(part, filter='data')
    with open(os.path.join(part, fetch_toolchain.DEV_MARK), 'w', encoding='utf-8') as f:
        f.write(want + '\n')
    os.replace(part, folder)
    return folder


def sources():
    return sorted(p for p in glob.glob(os.path.join(SOURCE, '**', '*.blood'), recursive=True) if p != MADE_FOR)


def made_for():
    """The hashes of the Python files, as the program holds them and tools/blood_run.py reads them."""
    names = sorted({os.path.relpath(p, HERE).replace(os.sep, '/') for pattern in REFERENCES for p in glob.glob(os.path.join(HERE, *pattern.split('/')))})
    return ' '.join(f'{blood_run.text_hash(os.path.join(HERE, *n.split("/")))}:{n}' for n in names)


def stamp(platform):
    """What a program was made of: the compiler, the system it is for, every source and the Python files it does the work of."""
    h = hashlib.sha256(f'{ARCHIVES[fetch_toolchain.host_platform()][1]} {platform} {made_for()}'.encode())
    for path in sources():
        with open(path, 'rb') as f:
            h.update(os.path.relpath(path, SOURCE).replace(os.sep, '/').encode() + b'\0' + f.read().replace(b'\r\n', b'\n') + b'\0')
    return h.hexdigest()


def default_out(platform):
    return os.path.join(SOURCE, 'recomparch-lift' + ('.exe' if platform == 'windows' else ''))


def build(platform, out, cache, ndk=None):
    """Builds the program for `platform` as `out`; returns its path."""
    host = fetch_toolchain.host_platform()
    if platform != host and platform != 'android':
        sys.exit(f'build_lifter: the {platform} program is built on that system')
    mark, made_of = out + '.stamp', stamp(platform)
    if os.path.isfile(out) and read(mark) == made_of:
        print(f'{out}: up to date')
        return out
    folder = compiler(cache)
    program = os.path.join(folder, 'bin', 'blood.exe') if host == 'windows' else os.path.join(folder, 'blood')
    env = dict(os.environ, BLOOD_TOOLCHAIN='local', BLOOD_CPU='generic')   # (generic: it runs on every processor the program does)
    kept = os.path.join(os.path.abspath(cache), 'blood-cache')
    if kept.startswith(ROOT + os.sep):      # (Blood refuses one inside the folder with the sources)
        kept = os.path.join(tempfile.gettempdir(), f'recomparch-blood-cache-{os.getuid() if hasattr(os, "getuid") else "own"}')
    for name, sub in (('BLOOD_CACHE_DIR', 'store'), ('BLOOD_PKG_CACHE', 'packages')):
        env[name] = os.path.join(kept, sub)
        os.makedirs(env[name], mode=0o700, exist_ok=True)
    if hasattr(os, 'getuid') and os.stat(kept).st_uid != os.getuid():
        sys.exit(f'build_lifter: {kept} belongs to somebody else: give another folder with --cache')
    if host != 'windows':
        env['BLOOD_STD_STORE'] = os.path.join(folder, 'std-store')
    if platform == 'android':
        if not ndk:
            sys.exit('build_lifter: --platform android needs --ndk')
        tools = glob.glob(os.path.join(ndk, 'toolchains', 'llvm', 'prebuilt', '*', 'bin'))
        env.update(ANDROID_NDK_HOME=os.path.abspath(ndk), ANDROID_NDK_ROOT=os.path.abspath(ndk))
    else:
        tools = [os.path.join(fetch_toolchain.developer_dir(cache, host), 'bin')]
    env['PATH'] = os.pathsep.join([*(t for t in tools if os.path.isdir(t)), folder, env['PATH']])
    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
    target = ['--target', ANDROID_TARGET] if platform == 'android' else []
    made = f'{os.path.abspath(out)}.{os.getpid()}.part' + ('.exe' if platform == 'windows' else '')
    with open(MADE_FOR, 'w', encoding='utf-8', newline='\n') as f:
        f.write('// SPDX-License-Identifier: GPL-3.0-or-later\n// Made by tools/build_lifter.py for every build: the Python files the program does the work of\n'
                f'namespace lift\n\nconst MADE_FOR: str = "{blood_run.MADE_FOR.decode()}{made_for()}{blood_run.MADE_FOR_END.decode()}"\n')
    run = subprocess.run([program, 'build', 'lift.main', '--release', *target, '-o', made], cwd=SOURCE, env=env)
    if run.returncode or not os.path.isfile(made):
        sys.exit('build_lifter: Blood could not build tools/blood (above)')
    os.replace(made, out)
    with open(mark, 'w', encoding='utf-8') as f:
        f.write(made_of)
    print(f'{out}: {os.path.getsize(out):,} bytes, Blood {BLOOD_VERSION}')
    return out


def copy_licences(folder, cache):
    """Blood's licence texts into a package's licenses folder: parts of its library are in the program."""
    os.makedirs(folder, exist_ok=True)
    for name, source in LICENCES.items():
        shutil.copyfile(os.path.join(compiler(cache), source), os.path.join(folder, name))
    return sorted(LICENCES)


def compare(program):
    """Every comparison with the Python lifters; stops at the first that fails."""
    repo = os.path.dirname(HERE)
    for test in sorted(glob.glob(os.path.join(SOURCE, 'test_same*.py'))):
        print('==', os.path.basename(test), flush=True)
        if subprocess.run([sys.executable, test, repo, program]).returncode:
            sys.exit(f'build_lifter: {os.path.basename(test)} failed')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--platform', choices=[*sorted(ARCHIVES), 'android'], default=fetch_toolchain.host_platform())
    ap.add_argument('--out')
    ap.add_argument('--cache', default=fetch_toolchain.default_cache())
    ap.add_argument('--ndk')
    ap.add_argument('--test', action='store_true')
    a = ap.parse_args()
    out = build(a.platform, a.out or default_out(a.platform), a.cache, a.ndk)
    if a.test:
        compare(os.path.abspath(out))


if __name__ == '__main__':
    main()
