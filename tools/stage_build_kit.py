#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Puts what a player's PC needs to build the game's code next to the program (which holds
none; the launcher builds it from the player's own disc), so nothing has to be installed:

  <app>/tools/*.py         the build scripts (tools/build_generated.py makes the C++ from the
                           installed disc, tools/build_game_dll.py compiles it)
  <app>/tools/data/        what they read: Dolphin's signature database, totaldb.dsy, which
                           names an experimental game's SDK functions (tools/new_game.py --local)
  <app>/runtime/           the runtime's sources: the override names the code calls
                           (PPC_OVERRIDE) and ppc_context.h / game_dll_support.cpp
  <app>/recipes/           every recipe (the address names are their union, as in the program)
  <app>/tools/llvm/, <app>/python/, <app>/licenses/   clang, lld and Python with their licences
                           (tools/fetch_toolchain.py)

The layout is the repository's, so the scripts work unchanged: the app folder is their root,
the disc installs to <app>/game/<id>/ (where the program puts it), the code goes to
<app>/generated/<game>/ and the library to <app>/game_code/<game>.dll.

Only files committed to git are copied: the project's own source (GPL-3.0-or-later), never anything
local such as game data, generated code or dumps.

With --cores-build (Windows; tools/package_all.ps1 -Hub, batch 10 of the Xbox cores plan), also
what an Xbox or Xbox 360 game's library is built with on the player's PC (tools/build_xbox_code.py):
  <app>/cores/x360/        the core's CMake project (cores/x360, MIT) and in sdk/ ReXGlue's SDK as
                           the program's build made it (<build>/cores/rexglue-install: bin/ with
                           its DLLs, which the game plays with, and its codegen tool; include/,
                           lib/, licenses/; BSD-3-Clause and its parts' licences)
  <app>/cores/xbox/        the core's CMake project and generate.py (MIT), and in xboxrecomp/ the
                           patched xboxrecomp source tools/fetch_cores.py fetched (MIT; its APU
                           from xemu LGPL-2.1-or-later), without its docs and sample cases
  <app>/python/capstone/   the disassembler xboxrecomp's pipeline uses (BSD-3-Clause), from a
                           Python on this PC that has it (pip install capstone)
  <app>/cores/kit_stamp.txt  one hash over all of it (tools/build_xbox_code.py write_kit_stamp):
                           a game's library built with another kit is "outdated" in the hub
  <app>/licenses/          rexglue/ (with SOURCE.txt), xboxrecomp-LICENSE.txt, xboxrecomp-LGPL-2.1.txt (xemu's
                           APU), capstone-LICENSE.txt, RecompArch-cores-x360/xbox-LICENSE.txt
Microsoft's C++ libraries and Windows SDK, which the build needs too, can't be shipped: the player
installs Visual Studio or its Build Tools (tools/build_xbox_code.py says so when they are missing).

--cores-build with --platform linux (tools/package_linux_hub.sh): the Xbox 360 part only (the original
Xbox core isn't built on Linux yet): cores/x360/ with sdk/ (ReXGlue's SDK as the Linux build made
it: lib/ with its .so files and static libraries, bin/rexglue, include/, licenses/), its licences
and the kit's stamp over them. No xboxrecomp and no capstone (they are the original Xbox's). The
player's PC needs CMake, Ninja and a C++ library (the g++ package) for the build, as Windows
players need the Build Tools (tools/build_xbox_code.py).

Usage:
  python tools/stage_build_kit.py --dest <app folder> [--app RecompArch_Brawl] [--platform windows|linux|android]
      [--cores-build <the program's build folder, with cores/rexglue-install>]
"""
import argparse
import glob
import os
import re
import shutil
import subprocess
import sys

TOOLS = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(TOOLS)
sys.path.insert(0, TOOLS)
import code_stamp  # noqa: E402  (the kit's file list, KIT_LIST)
import fetch_toolchain  # noqa: E402


def tracked(*paths):
    """The files git tracks under paths (repository-relative, '/' separated)."""
    out = subprocess.run(['git', 'ls-files', '-z', '--', *paths], cwd=REPO, capture_output=True, check=True).stdout
    return [p for p in out.decode('utf-8').split('\0') if p]


def kit_files():
    """The project files the kit holds."""
    files = [p for p in tracked('tools') if p.count('/') == 1 and p.endswith('.py')]   # tools/*.py, no tests
    files += tracked('tools/data')   # data the scripts read: Dolphin's signature database (README.md there)
    # (.inl: the DSP interpreter's handlers, which recompiled DSP microcode builds into a game's
    # library, runtime/audio/dsp_lle/aot/dll_shim)
    files += [p for p in tracked('runtime') if p.endswith(('.h', '.cpp', '.inc', '.inl'))]
    files += tracked('recipes')
    files += [p for p in tracked('LICENSE', 'COPYING') if '/' not in p]                 # this project's licence
    # and its credits (Dolphin, BlackKnightRecomp, the libraries): the Android app gets its project
    # files only through this kit, so this is how CREDITS.md reaches it
    files += [p for p in tracked('CREDITS.md') if '/' not in p]
    return files


def copy_file(src, dst):
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    shutil.copy2(src, dst)


def find_capstone():
    """The capstone package folder (capstone/__init__.py and lib/capstone.dll) of a Python on this
    PC: this one's, else RECOMP_CAPSTONE_DIR, else each Python the py launcher knows. capstone 5
    loads its DLL with ctypes, so the package works with the kit's Python of another version."""
    try:
        import capstone
        return os.path.dirname(capstone.__file__)
    except ImportError:
        pass
    if os.environ.get('RECOMP_CAPSTONE_DIR'):
        return os.environ['RECOMP_CAPSTONE_DIR']
    if shutil.which('py'):
        listed = subprocess.run(['py', '-0p'], capture_output=True, text=True).stdout
        for line in listed.splitlines():
            # " -V:3.14          C:\Program Files\Python314\python.exe": the path may hold spaces
            m = re.search(r'([A-Za-z]:\\.*python\.exe)\s*$', line, re.IGNORECASE)
            if not m:
                continue
            exe = m.group(1)
            r = subprocess.run([exe, '-c', 'import capstone, os; print(os.path.dirname(capstone.__file__))'],
                               capture_output=True, text=True)
            if r.returncode == 0 and r.stdout.strip():
                return r.stdout.strip()
    return None


def stage_cores(dest, cores_build, platform='windows'):
    """The Xbox / Xbox 360 part of the kit (see the top; Linux: the Xbox 360's). Returns the
    number of files."""
    import build_xbox_code
    windows = platform == 'windows'
    consoles = ('x360', 'xbox') if windows else ('x360',)   # (the original Xbox isn't built on Linux yet)
    n = 0
    stamp_parts = []
    # the cores' own CMake projects as committed (their sources, templates, patches, licences)
    for rel in tracked(*(f'cores/{c}' for c in consoles)):
        copy_file(os.path.join(REPO, *rel.split('/')), os.path.join(dest, *rel.split('/')))
        stamp_parts.append((rel, os.path.join(REPO, *rel.split('/'))))
        n += 1
    # what they build against that the program's own files hold: the family interface (already
    # in the kit's runtime/), the Xbox recipes (already in recipes/), the pinned compiler
    for rel in tracked('runtime/family/family.h', *(f'recipes/{c}' for c in consoles), 'tools/fetch_toolchain.py',
                       'tools/build_xbox_code.py'):
        stamp_parts.append((rel, os.path.join(REPO, *rel.split('/'))))
    # ReXGlue's SDK as the program's build installed it (the same build its DLLs are from)
    sdk = os.path.join(cores_build, 'cores', 'rexglue-install')
    if not os.path.exists(os.path.join(sdk, 'lib', 'cmake', 'rexglue', 'rexglueConfig.cmake')):
        sys.exit(f'stage_build_kit: no ReXGlue SDK in {sdk} (build with -DRECOMP_BUILD_CORES=ON first)')
    sdk_dest = os.path.join(dest, 'cores', 'x360', 'sdk')
    for root, dirs, files in os.walk(sdk):
        dirs[:] = [d for d in dirs if d != 'logs']   # (ReXGlue's own log folder, from a run of its tool)
        for f in files:
            if f.endswith('.pdb'):
                continue
            src = os.path.join(root, f)
            copy_file(src, os.path.join(sdk_dest, os.path.relpath(src, sdk)))
            n += 1
    # the patched toolkits' sources: xboxrecomp's for the build, both stamps for the kit's stamp
    for key in (('rexglue', 'xboxrecomp') if windows else ('rexglue',)):
        d = subprocess.run([sys.executable, os.path.join(TOOLS, 'fetch_cores.py'), '--print-dir', key],
                           capture_output=True, text=True).stdout.strip()
        mark = os.path.join(d, '.recomparch-source')
        if not os.path.exists(mark):
            sys.exit(f'stage_build_kit: {key} is not fetched ({d}): python tools/fetch_cores.py {key}')
        stamp_parts.append((f'{key}/.recomparch-source', mark))
        if key != 'xboxrecomp':
            # where the source of what ships of ReXGlue is (its codegen tool is GPL-2.0-or-later,
            # its audio library holds LGPL FFmpeg and libmspack): the official repository at the
            # pinned commit, its submodules at their pins, with RecompArch's patches, which are in
            # RecompArch's repository at the release's commit (cores/x360/patches/rexglue)
            with open(mark, encoding='utf-8') as f:
                source = f.read()
            os.makedirs(os.path.join(dest, 'licenses', 'rexglue'), exist_ok=True)
            with open(os.path.join(dest, 'licenses', 'rexglue', 'SOURCE.txt'), 'w', encoding='utf-8', newline='\n') as f:
                f.write('The ReXGlue SDK in cores/x360/sdk/ (its DLLs, its rexglue codegen tool, headers and\n'
                        'libraries) was built from this source, which is its complete corresponding source:\n\n'
                        + source +
                        '\nThe repository is https://github.com/rexglue/rexglue-sdk (its third-party libraries,\n'
                        'FFmpeg and libmspack among them, are its submodules at the commits that commit pins).\n'
                        'The patches named above are in RecompArch\'s repository,\n'
                        'https://github.com/Flankrat/RecompArch, folder cores/x360/patches/rexglue, at the commit\n'
                        'this release was built from; tools/fetch_cores.py there fetches and patches it the same way.\n')
            continue
        # its committed files (as patched) and the files the patches added, without its docs and
        # sample cases, and never what a run of its pipeline left in the folder. (Its tests stay:
        # src/d3d's CMakeLists adds tests/d3d8_smoke as a subdirectory whatever is configured,
        # and the first packaged Sonic Riders build stopped at configure without it.)
        listed = subprocess.run(['git', '-C', d, 'ls-files', '-z', '--cached', '--others', '--exclude-standard'],
                                capture_output=True, check=True).stdout.decode('utf-8').split('\0')
        for rel in [p for p in listed if p] + ['.recomparch-source']:
            if rel.split('/')[0] in ('docs', 'cases', '.github') or '/output/' in f'/{rel}':
                continue
            src = os.path.join(d, *rel.split('/'))
            if os.path.isfile(src):
                copy_file(src, os.path.join(dest, 'cores', 'xbox', 'xboxrecomp', *rel.split('/')))
                n += 1
        lic = os.path.join(dest, 'licenses')
        copy_file(os.path.join(d, 'LICENSE'), os.path.join(lic, 'xboxrecomp-LICENSE.txt'))
        for f in glob.glob(os.path.join(d, 'LICENSES', '*')):
            copy_file(f, os.path.join(lic, 'xboxrecomp-' + os.path.basename(f)))
    # the cores' own licence (MIT: cores/x360, cores/xbox, family.h) next to the others too
    for console in consoles:
        copy_file(os.path.join(REPO, 'cores', console, 'LICENSE'),
                  os.path.join(dest, 'licenses', f'RecompArch-cores-{console}-LICENSE.txt'))
    # ReXGlue's licences (its own and its parts') where the package's licences are
    for root, dirs, files in os.walk(os.path.join(sdk, 'licenses')):
        for f in files:
            src = os.path.join(root, f)
            copy_file(src, os.path.join(dest, 'licenses', 'rexglue', os.path.relpath(src, os.path.join(sdk, 'licenses'))))
    for f in ('rexglue-COPYING.txt', 'rexglue-NOTICE.txt'):
        if os.path.exists(os.path.join(sdk, 'bin', f)):
            copy_file(os.path.join(sdk, 'bin', f), os.path.join(dest, 'licenses', 'rexglue', f))
    if os.path.exists(os.path.join(sdk, 'LICENSE')):
        copy_file(os.path.join(sdk, 'LICENSE'), os.path.join(dest, 'licenses', 'rexglue', 'LICENSE.txt'))
    if not windows:
        stamp = build_xbox_code.write_kit_stamp(dest, stamp_parts)
        print(f'{n} Xbox 360 build kit files in {dest}/cores (kit stamp {stamp})')
        return n
    # capstone for xboxrecomp's pipeline, in the kit's Python's own folder (its ._pth lists it)
    cap = find_capstone()
    if not cap or not os.path.exists(os.path.join(cap, '__init__.py')):
        sys.exit('stage_build_kit: no Python here has capstone (pip install capstone), which the Xbox build needs')
    cap_dest = os.path.join(dest, 'python', 'capstone')
    for root, dirs, files in os.walk(cap):
        dirs[:] = [x for x in dirs if x not in ('__pycache__', 'include')]
        for f in files:
            src = os.path.join(root, f)
            copy_file(src, os.path.join(cap_dest, os.path.relpath(src, cap)))
            n += 1
    info = glob.glob(os.path.join(os.path.dirname(cap), 'capstone-*.dist-info', 'LICENSE*'))
    if not info:
        sys.exit(f'stage_build_kit: capstone\'s licence is not next to {cap} (capstone-*.dist-info/LICENSE.TXT)')
    copy_file(info[0], os.path.join(dest, 'licenses', 'capstone-LICENSE.txt'))
    stamp = build_xbox_code.write_kit_stamp(dest, stamp_parts)
    print(f'{n} Xbox / Xbox 360 build kit files in {dest}\\cores (kit stamp {stamp}; capstone from {cap})')
    return n


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--dest', required=True, help='the program folder (next to the exe)')
    ap.add_argument('--app', default='the program', help="the program's name (licenses/README-tools.txt)")
    # android: the project files only; the Android app brings its own Python and clang/lld
    # (tools/package_android.sh, tools/build_android_toolchain.sh)
    ap.add_argument('--platform', choices=sorted([*fetch_toolchain.FILES, 'android']), default='windows')
    ap.add_argument('--cache', default=fetch_toolchain.default_cache())
    ap.add_argument('--cores-build', help="Windows: the program's build folder (with cores/rexglue-install): "
                                          'also stage the Xbox / Xbox 360 build kit (see the top)')
    a = ap.parse_args()
    if a.cores_build and a.platform not in ('windows', 'linux'):
        sys.exit('stage_build_kit: --cores-build is for the Windows and Linux kits (Android builds the Xbox 360 library in its own app)')
    files = kit_files()
    for rel in files:
        dst = os.path.join(a.dest, *rel.split('/'))
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        shutil.copy2(os.path.join(REPO, *rel.split('/')), dst)
    # the kit's own list: staged over an older kit (an update), files it no longer has may
    # stay behind; tools/code_stamp.py and the override scan only count the listed ones
    with open(os.path.join(a.dest, code_stamp.KIT_LIST), 'w', encoding='utf-8', newline='\n') as f:
        f.write('\n'.join(sorted(files)) + '\n')
    print(f'{len(files)} project files in {a.dest}')
    if a.platform == 'android':
        return
    if a.cores_build:
        stage_cores(a.dest, os.path.abspath(a.cores_build), a.platform)
    sys.argv = [sys.argv[0], '--dest', a.dest, '--app', a.app, '--platform', a.platform, '--cache', a.cache]
    fetch_toolchain.main()


if __name__ == '__main__':
    main()
