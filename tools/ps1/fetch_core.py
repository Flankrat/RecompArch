#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Fetches the parts of Beetle PSX (Mednafen's PlayStation module, kept up by libretro) that the PlayStation
family builds on, pinned by commit, with RecompArch's patches applied.

  https://github.com/libretro/beetle-psx-libretro   GPL-2.0-or-later (Mednafen Team and others)

Only the files listed in runtime/ps1/core/files.txt are ever fetched. Left out on purpose, and never on this
computer: the parts with keys or decryption, patches and lists of commercial games, the built-in system ROM, the
Video CD player, the Ogg Vorbis decoder (it carries no licence text), the run-time compiler and libretro's
frontend. The commit id is a checksum of the whole tree, so what arrives is what was looked at.

  runtime/ps1/core/files.txt    the files
  runtime/ps1/core/patches/     applied in order: 0001 puts back copyright notices that files lost on
                                their way from Mednafen and adds them to files split off from Mednafen's, 0002
                                is our own small files for parts left out, 0003 lets compiled code take turns
                                with the interpreter, 0004 has the drawing chip ask the DMA for more while
                                its FIFO has room, as GP1(04h) = 1 says, 0005 lets the DMA say that a list has
                                ended also where its link leads out of memory, 0006 lets the DMA wait
                                within a block while that FIFO is full, 0007 lets the disc drive take a
                                disc that RecompArch's own reader has open, and mends the checksums of
                                the sectors it makes whole, 0008 lets the controllers' port take in a
                                byte with the first one that goes out

Twelve files are not fetched because nobody wrote "or any later version" for them (NOT_TAKEN below): libretro's people made
them new, without a notice, and the repository only holds the text of GPL 2. Where the core includes one, 0002 has a file of
ours under its name, written from what the core's own code calls. Four files without a notice of their own are taken:
  mednafen/mednafen-types.h          Mednafen's own types.h; its release says "version 2 or later" throughout
  mednafen/state_helpers.h           taken out of Mednafen's state.h, which says so (0001 adds that notice)
  mednafen/psx/gpu_thread.c          no file by itself: gpu.c, whose own notice says so, includes it at its end
  libretro-common/string/rstrtod_pow5.inc   calculated numbers (powers of five), part of rstrtod.c (MIT)

Each version goes into a folder of its own, <cache>/beetle-psx-<commit>-<patches>/, with a .recomparch-source file that
says what it is. The cache is $RECOMP_TOOLCHAIN_CACHE when set, else build/toolchain-cache in this checkout.

Usage:
  python tools/ps1/fetch_core.py [--cache DIR]                fetches (or says that it is there), prints the folder
  python tools/ps1/fetch_core.py --print-dir [--cache DIR]
  python tools/ps1/fetch_core.py --check [--cache DIR]        exit 1 when it is not fetched

Needs git, and the network the first time.
"""
import argparse
import hashlib
import os
import shutil
import subprocess
import sys

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
HERE = os.path.join(REPO, 'runtime', 'ps1', 'core')
URL = 'https://github.com/libretro/beetle-psx-libretro.git'
COMMIT = 'c440c1614f6f9b03366b02f74b6c794f762d022b'   # Dec 22 2026
STAMP = '.recomparch-source'

NOT_TAKEN = ('beetle_psx_globals.h', 'libretro_options.h', 'osd_message.h', 'mednafen/mapped_readahead.h',
             'mednafen/page_pool.h', 'pgxp/pgxp_cpu_dispatch.c', 'pgxp/pgxp_picture.h', 'pgxp/pgxp_state.h', 'rhi/rhi_intf.h',
             'rhi/rhi_pgxp_depth.h', 'rhi/rhi_resolution.h', 'rhi/tt_trace.h')

# (file, from, up to but without, what comes instead): pieces that aren't taken. The first compares a program's code
# with a stretch of the console maker's library; its instruction words are neither used nor repeated here. The others are
# the reader of side files that replace a disc's subchannel data: a disc image is read for what it holds, nothing else.
IMAGE = 'mednafen/cdrom/CDAccess_Image.c'
CUTS = [('mednafen/psx/cpu.c', '/* libetc VSync: a countdown', 'void CPU_SetPollLoops(',
         '''/* (RecompArch: a test for a loop of the console maker's library is left out) */
static unsigned poll_vsync_test(const patch_manager_loop_t *loop)
{
   (void)loop;
   return 0;
}

'''),
        (IMAGE, 'static int    CDAccess_Image_LoadSBI(', 'static bool   CDAccess_Image_ImageOpen(', ''),
        (IMAGE, 'static int CDAccess_Image_LoadSBI(', '/* In-place ASCII uppercase. */',
         '/* (RecompArch: side files with other subchannel data are not read; left out here and where they were used) */\n\n'),
        (IMAGE, '   /* Load SBI file, if present */', 'cleanup:\n', ''),
        (IMAGE, '   if (!subq_map_empty(&self->SubQReplaceMap))', '   for (i = 0; i < 96; i++)', '')]


def default_cache():
    return os.environ.get('RECOMP_TOOLCHAIN_CACHE') or os.path.join(REPO, 'build', 'toolchain-cache')


def wanted():
    with open(os.path.join(HERE, 'files.txt'), encoding='utf-8') as f:
        names = [line.strip() for line in f if line.strip() and not line.startswith('#')]
    if set(names) & set(NOT_TAKEN):
        sys.exit(f'files.txt lists files that are not taken: {sorted(set(names) & set(NOT_TAKEN))}')
    return names


def patches():
    folder = os.path.join(HERE, 'patches')
    out = []
    for name in sorted(os.listdir(folder)):
        if name.endswith('.patch'):
            with open(os.path.join(folder, name), 'rb') as f:
                out.append((name, f.read().replace(b'\r\n', b'\n')))   # (an old checkout may hold CRLF)
    return out


def stamp():
    lines = [f'beetle-psx {URL} commit {COMMIT}', f'files sha256 {hashlib.sha256(chr(10).join(wanted()).encode()).hexdigest()}']
    lines += [f'cut {name} {hashlib.sha256((a + b + c).encode()).hexdigest()[:16]}' for name, a, b, c in CUTS]
    lines += [f'patch {name} sha256 {hashlib.sha256(data).hexdigest()}' for name, data in patches()]
    return '\n'.join(lines) + '\n'


def folder_of(cache):
    return os.path.join(cache, f'beetle-psx-{COMMIT[:10]}-{hashlib.sha256(stamp().encode()).hexdigest()[:10]}')


def is_fetched(cache):
    try:
        with open(os.path.join(folder_of(cache), STAMP), encoding='utf-8') as f:
            return f.read() == stamp()
    except OSError:
        return False


def git(*args, cwd, data=None):
    # the folder may lie inside another repository (RecompArch's own, or one this git can't read): don't look further up
    env = dict(os.environ, GIT_CEILING_DIRECTORIES=os.path.dirname(os.path.realpath(cwd)))
    for name in ('GIT_DIR', 'GIT_WORK_TREE', 'GIT_INDEX_FILE'):
        env.pop(name, None)
    subprocess.run(['git', '-c', 'core.autocrlf=false', '-c', 'advice.detachedHead=false', *args],
                   cwd=os.path.realpath(cwd), check=True, input=data, env=env)


def cut(root, name, start, end, instead):
    path = os.path.join(root, *name.split('/'))
    with open(path, 'rb') as f:
        text = f.read().decode('utf-8')
    at = text.find(start)
    stop = text.find(end, at)
    if at < 0 or stop < 0 or text.count(start) != 1:
        sys.exit(f'{name}: the piece to leave out was not found once; the source changed (CUTS in tools/ps1/fetch_core.py)')
    with open(path, 'wb') as f:
        f.write((text[:at] + instead + text[stop:]).encode('utf-8'))


def fetch(cache):
    out = folder_of(cache)
    if is_fetched(cache):
        return out
    tmp = out + '.tmp'
    if os.path.exists(tmp):
        shutil.rmtree(tmp)        # (only ever this tool's own half-made folder)
    if os.path.exists(out):
        sys.exit(f'{out} is there but not complete. Move it away and run this again.')
    os.makedirs(tmp)
    git('init', '-q', cwd=tmp)
    git('remote', 'add', 'origin', URL, cwd=tmp)
    git('config', 'core.sparseCheckout', 'true', cwd=tmp)
    with open(os.path.join(tmp, '.git', 'info', 'sparse-checkout'), 'w', encoding='utf-8', newline='\n') as f:
        f.write(''.join(f'/{name}\n' for name in wanted()))
    # (blob:none: a file that isn't listed is not even downloaded)
    git('fetch', '-q', '--depth', '1', '--filter=blob:none', 'origin', COMMIT, cwd=tmp)
    git('checkout', '-q', 'FETCH_HEAD', cwd=tmp)
    head = subprocess.run(['git', 'rev-parse', 'HEAD'], cwd=tmp, check=True, capture_output=True, text=True).stdout.strip()
    if head != COMMIT:
        sys.exit(f'got commit {head}, not the pinned {COMMIT}')
    there = sorted(os.path.relpath(os.path.join(d, n), tmp).replace(os.sep, '/')
                   for d, _, names in os.walk(tmp) for n in names if '.git' not in os.path.relpath(d, tmp).split(os.sep))
    if there != sorted(wanted()):
        sys.exit(f'the files that arrived are not the listed ones: {sorted(set(there) ^ set(wanted()))[:5]}')
    shutil.rmtree(os.path.join(tmp, '.git'), onerror=_writable)
    for piece in CUTS:
        cut(tmp, *piece)
    for name, data in patches():
        git('apply', '--whitespace=nowarn', '-', cwd=tmp, data=data)
    with open(os.path.join(tmp, STAMP), 'w', encoding='utf-8', newline='\n') as f:
        f.write(stamp())
    os.rename(tmp, out)
    return out


def _writable(function, path, _):
    os.chmod(path, 0o700)         # (git makes its objects read-only, which stops Windows)
    function(path)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--cache', help='cache folder')
    ap.add_argument('--print-dir', action='store_true', help='print the folder and exit')
    ap.add_argument('--check', action='store_true', help='exit 1 when it is not fetched')
    args = ap.parse_args()
    cache = os.path.abspath(args.cache or default_cache())
    if args.check:
        return 0 if is_fetched(cache) else 1
    print(folder_of(cache) if args.print_dir else fetch(cache))
    return 0


if __name__ == '__main__':
    sys.exit(main())
