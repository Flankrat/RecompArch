#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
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

Only files committed to git are copied: the project's own source (GPL-2.0-or-later), never anything
local such as game data, generated code or dumps.

Usage:
  python tools/stage_build_kit.py --dest <app folder> [--app BrawlRecomp] [--platform windows|linux|android]
"""
import argparse
import os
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


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--dest', required=True, help='the program folder (next to the exe)')
    ap.add_argument('--app', default='the program', help="the program's name (licenses/README-tools.txt)")
    # android: the project files only; the Android app brings its own Python and clang/lld
    # (tools/package_android.sh, tools/build_android_toolchain.sh)
    ap.add_argument('--platform', choices=sorted([*fetch_toolchain.FILES, 'android']), default='windows')
    ap.add_argument('--cache', default=os.path.join(REPO, 'build', 'toolchain-cache'))
    a = ap.parse_args()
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
    sys.argv = [sys.argv[0], '--dest', a.dest, '--app', a.app, '--platform', a.platform, '--cache', a.cache]
    fetch_toolchain.main()


if __name__ == '__main__':
    main()
