#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Builds an Xbox 360 or original Xbox game's console family library on the player's PC, from
their own installed disc, with the build kit next to RecompArch.exe (batch 10 of the Xbox cores
plan). tools/build_game_code.py hands a game whose recipe's core is core_x360 / core_xbox to this
script, so the launcher's "Build" works for every console the same way.

  python tools/build_xbox_code.py --game <recipe folder> --out <library>
      [--work <folder>] [--install <folder>] [--progress <file>] [--status <file>] [--jobs N]
      [--check | --if-changed]
  python tools/build_xbox_code.py --find-tools        (what it would build with, then stop)

Steps (progress and status in tools/build_game_code.py's format):
  Xbox 360  cores/x360 (CMake) against the ReXGlue SDK the release ships: ReXGlue's codegen turns
            the installed default.xex into C++, which is compiled and linked into the game's
            library (cores/x360/templates; host/x360_family.cpp, runtime/family/family.h).
  Xbox      cores/xbox/generate.py (xboxrecomp's Python pipeline: default.xbe -> C), then
            cores/xbox (CMake) with the xboxrecomp toolkit the release ships.
Each core's CMake project is configured with RECOMP_CORE_PLAYER_BUILD=ON: only that game's
library, no program, self-test or icon. The library goes to --out (the hub passes
games/<Name>/game_code/<game>.dll, runtime/external.h External_FamilyPath), its picture next to
it (<game>.png, tools/game_icon.py) and the build kit's stamp as <library>.stamp (the hub
compares it with cores/kit_stamp.txt after an update, External_Outdated).

What it builds with:
  - the kit's clang and lld (tools/llvm/bin, the pinned LLVM; a development checkout: the one
    tools/fetch_toolchain.py --developer fetched);
  - the cores' toolkits as the release built them: cores/x360/sdk/ next to the program holds
    ReXGlue's SDK (bin/ with its DLLs and codegen tool, include/, lib/), cores/xbox/xboxrecomp/ the
    patched xboxrecomp source (a development checkout: RECOMP_REXSDK_PREFIX and the toolkit
    tools/fetch_cores.py fetched);
  - Windows: nothing installed. The cores' code is built for x86_64-w64-mingw32 (cmake/llvm-mingw-
    toolchain.cmake) against what the kit ships: tools/mingw (the MinGW-w64 headers and import
    libraries, LLVM's libc++ / libunwind, DirectX-Headers), compiler-rt's builtins in the kit's
    clang folder, llvm-ar, and tools/cmake and tools/ninja (tools/fetch_toolchain.py
    stage_mingw_kit). ReXGlue's SDK in the kit was built the same way by the release, so the C++
    library matches. The library uses the C runtime Windows carries (the UCRT). A development
    checkout uses the toolchain cache's sysroot (tools/fetch_toolchain.py --mingw) and a CMake and
    Ninja on the PATH (or RECOMP_CMAKE / RECOMP_NINJA).
  - Linux: the system's own C++
    library and headers (Debian/Ubuntu package g++), CMake and Ninja, found on the PATH. The kit
    has the same clang and lld, ReXGlue's SDK (cores/x360/sdk/: lib/ with its .so files, bin/rexglue,
    include/) and cores/x360. The game's library gets a run path to the kit's SDK relative to where
    it will sit ($ORIGIN/../../../cores/x360/sdk/lib from games/<Name>/game_code/), so the
    portable hub folder can still be moved.
  - Android (the app; Xbox 360 games only; batch 12 stage 3): everything comes with an APK built with
    the Xbox 360 build kit (tools/package_android.sh -x): CMake, Ninja, clang/lld and ReXGlue's codegen
    tool built for Android, the NDK's sysroot (the C++ library ReXGlue's Android libraries were built
    with), ReXGlue's SDK. tools/android_cores.py says where each is and links them into place. The same
    project and flags as the PC's Android cross build (cmake/cores.cmake), so the library is the same.

A build folder set up by the same configure command is not set up again (configure_again): Ninja then
compiles only what changed or was left, so a stopped build goes on where it was.

What a build keeps (the same rules as a GameCube/Wii build, tools/build_game_code.py; DESIGN.md
"Build files like GC/Wii"): the finished library only in games/<Name>/game_code/ (moved there from
CMake's output folder, install_library: no second copy), and in the work folder what a quicker
rebuild needs: the generated code (Xbox 360: ReXGlue's C++ and its precompiled header; Xbox:
xbox-gen/), the objects and Ninja's records. The original Xbox's reading step (generate.py) runs
again only when what it reads changed (generation_inputs), as GameCube/Wii's analysis does, and
leaves unchanged C files as they were. Nothing is removed after a successful build, as a
GameCube/Wii build removes nothing; the hub's "Kept for quicker rebuilds" line removes the whole
work folder when the player asks (runtime/cpu/game_build.cpp GameBuild_ClearCache).

--work: the build's own files (games/<Name>/build in the hub); --install: the folder holding the
installed release's <release id>/ folder (default: <work>/../game, the hub's games/<Name>/game).
--check / --if-changed (the launcher after an update): the library is "unchanged" while its stamp
equals the kit's. With another stamp the game is looked at by itself, as a GameCube/Wii game is:
the last build left a record of every file it read (tools/xbox_code_inputs.py). All of them the
same: the library stands for this kit too, its stamp is renewed and nothing is built. A changed code
generator makes the game's code again, which is then compared. Anything different or unknown: --check
says "changed", --if-changed builds.
Nothing is written into the kit: it may sit in a folder the player can't write to. (ReXGlue's codegen
tool keeps its logs, and whatever else it may write, in <work>/rexglue/: REX_APP_ROOT.)
"""
import argparse
import glob
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import time

# no __pycache__ in the kit's tools/, from here or from the scripts started below
sys.dont_write_bytecode = True
os.environ['PYTHONDONTWRITEBYTECODE'] = '1'

TOOLS = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(TOOLS)
WINDOWS = os.name == 'nt'
EXE = '.exe' if WINDOWS else ''
NO_KIT = ('This program\'s build kit is incomplete (it brings everything Xbox and Xbox 360 games are '
          'built with: tools/mingw, tools/cmake, tools/ninja): update or reinstall the program, then build again')
NO_LINUX_TOOLS = ('Xbox and Xbox 360 games are built with your system\'s C++ library, CMake and Ninja, which this program '
                  'can\'t bring with it: install them (Debian / Ubuntu: sudo apt install g++ cmake ninja-build; '
                  'Fedora: sudo dnf install gcc-c++ cmake ninja-build), then build again')


def replace_text(path, text):
    """Writes text to path all at once (as tools/build_game_code.py does)."""
    if not path:
        return
    tmp = path + '.tmp'
    with open(tmp, 'w', encoding='utf-8', newline='\n') as f:
        f.write(text)
    for _ in range(50):
        try:
            os.replace(tmp, path)
            return
        except PermissionError:
            time.sleep(0.02)


def find_recipe(game):
    """(recipe dict, recipe folder) of recipes/<console>/<game>/."""
    for p in glob.glob(os.path.join(ROOT, 'recipes', '*', game, 'recipe.json')):
        with open(p, encoding='utf-8') as f:
            return json.load(f), os.path.dirname(p)
    return None, None


def is_external(game):
    """Whether the recipe's core is one of the Xbox cores (tools/build_game_code.py asks)."""
    r, _ = find_recipe(game)
    return bool(r) and r.get('core') in ('core_x360', 'core_xbox')


# ---------------------------------------------------------------- the tools
def find_windows_tool(name):
    """cmake.exe / ninja.exe: RECOMP_CMAKE / RECOMP_NINJA, else the kit's (tools/cmake/bin,
    tools/ninja), else one on the PATH (a development checkout)."""
    override = os.environ.get('RECOMP_' + name.upper())
    if override:
        return override
    kit = os.path.join(ROOT, 'tools', 'cmake', 'bin', 'cmake.exe') if name == 'cmake' else \
        os.path.join(ROOT, 'tools', 'ninja', 'ninja.exe')
    if os.path.exists(kit):
        return kit
    return shutil.which(name)


def find_mingw():
    """The MinGW-w64 sysroot the cores build against (cmake/llvm-mingw-toolchain.cmake's
    RECOMP_MINGW_DIR): the kit's tools/mingw, else RECOMP_MINGW_DIR, else the toolchain cache's
    (tools/fetch_toolchain.py --mingw). None when there is none."""
    have = lambda d: d and os.path.isdir(os.path.join(d, 'include', 'c++', 'v1'))
    kit = os.path.join(ROOT, 'tools', 'mingw')
    if have(kit):
        return kit
    if have(os.environ.get('RECOMP_MINGW_DIR')):
        return os.environ['RECOMP_MINGW_DIR']
    sys.path.insert(0, TOOLS)
    import fetch_toolchain
    dev = fetch_toolchain.mingw_dir(fetch_toolchain.default_cache())
    return dev if have(dev) else None


def clean_windows_env():
    """This process's environment without a Visual Studio developer prompt's settings (INCLUDE,
    LIB, ...), which would add Microsoft's headers and libraries to the MinGW build."""
    env = dict(os.environ)
    for k in ('INCLUDE', 'LIB', 'LIBPATH', 'EXTERNAL_INCLUDE', 'CL', '_CL_', 'LINK', '_LINK_', 'CC', 'CXX',
              'CFLAGS', 'CXXFLAGS', 'LDFLAGS'):
        for key in [x for x in env if x.upper() == k]:
            del env[key]
    return env

def find_llvm():
    """The folder with clang.exe and lld-link.exe: the kit's, else the developer one."""
    kit = os.path.join(ROOT, 'tools', 'llvm', 'bin')
    if os.path.exists(os.path.join(kit, 'clang' + EXE)):
        return kit
    sys.path.insert(0, TOOLS)
    import fetch_toolchain
    dev = os.path.join(fetch_toolchain.developer_dir(fetch_toolchain.default_cache(), 'windows' if WINDOWS else 'linux'), 'bin')
    return dev if os.path.exists(os.path.join(dev, 'clang' + EXE)) else None


def compiler_names(llvm, work):
    """clang's drivers by name (clang++ for ReXGlue's GNU-style build, clang-cl for xboxrecomp's):
    clang picks its driver by the name it is started as, and the kit has only clang.exe
    (tools/fetch_toolchain.py). They go into the game's work folder (llvm-bin/: hard links, which
    take no room, or copies on another drive), never next to the kit's clang: the GameCube/Wii
    build (tools/build_game_dll.py) takes a clang++.exe there over clang.exe, which would change
    its compile commands, and so its "changed" check, for every game. Away from its own folder
    clang doesn't find its headers by itself, so it is told where they are (-resource-dir).
    A developer's LLVM folder (tools/fetch_toolchain.py --developer) has every name already.
    Linux: clang and clang++ (the kit has bin/clang and bin/ld.lld; clang finds the ld.lld
    next to itself for -fuse-ld=lld).
    Windows (the MinGW build, cmake/llvm-mingw-toolchain.cmake): clang, clang++, ld.lld (lld's
    GNU-style linker: the kit's lld-link.exe is the same program), llvm-ar and llvm-ranlib (one
    program too), in <work>/llvm/bin, the layout the toolchain file expects (RECOMP_LLVM_DIR).
    Returns (folder, flags for clang / clang++, flags for clang-cl)."""
    names = (('clang', 'clang'), ('clang++', 'clang'), ('ld.lld', 'lld-link'), ('llvm-ar', 'llvm-ar'),
             ('llvm-ranlib', 'llvm-ar')) if WINDOWS else \
            (('clang', 'clang'), ('clang++', 'clang'), ('ld.lld', 'ld.lld'))
    if all(os.path.exists(os.path.join(llvm, n + EXE)) for n, _ in names) and \
            not os.path.exists(os.path.join(ROOT, 'tools', 'llvm', 'bin', 'clang' + EXE)):
        return llvm, [], []
    out = os.path.join(work, 'llvm', 'bin') if WINDOWS else os.path.join(work, 'llvm-bin')
    os.makedirs(out, exist_ok=True)
    for name, src in names:
        src = os.path.join(llvm, src + EXE)
        dst = os.path.join(out, name + EXE)
        if os.path.exists(dst):
            # (the same file still, or the same size for a copy: an update that replaced the kit's
            # clang left an old one here, which is made again)
            if os.path.samefile(dst, src) or (os.path.getsize(dst) == os.path.getsize(src) and
                                              os.path.getmtime(dst) >= os.path.getmtime(src)):
                continue
            os.remove(dst)
        try:
            os.link(src, dst)
        except OSError:
            shutil.copy2(src, dst)
    res = sorted(glob.glob(os.path.join(llvm, '..', 'lib', 'clang', '*')))
    if not res:
        return out, [], []
    res = os.path.abspath(res[-1]).replace('\\', '/')
    # (these go into CMake's flag strings, split at spaces: a folder with a space is quoted)
    if ' ' in res:
        return out, [f'"-resource-dir={res}"'], [f'"/clang:-resource-dir={res}"']
    return out, [f'-resource-dir={res}'], [f'/clang:-resource-dir={res}']


def find_cxx_headers():
    """Linux: where the system's C++ standard library headers are (the g++ package's
    /usr/include/c++/<n>/vector), or None. The kit's clang compiles the game's recompiled C++ with
    them, as ReXGlue's own build does; none are shipped with the program."""
    for d in sorted(glob.glob('/usr/include/c++/*'), reverse=True):
        if os.path.exists(os.path.join(d, 'vector')):
            return d
    return None


def find_rexglue_sdk():
    """ReXGlue's SDK as the release built it: cores/x360/sdk next to the program (bin, include,
    lib), else RECOMP_REXSDK_PREFIX (a developer's build's <build>/cores/rexglue-install)."""
    kit = os.path.join(ROOT, 'cores', 'x360', 'sdk')
    if os.path.exists(os.path.join(kit, 'lib', 'cmake', 'rexglue', 'rexglueConfig.cmake')):
        return kit
    dev = os.environ.get('RECOMP_REXSDK_PREFIX')
    if dev and os.path.exists(os.path.join(dev, 'lib', 'cmake', 'rexglue', 'rexglueConfig.cmake')):
        return dev
    return None


def find_xboxrecomp():
    """The patched xboxrecomp source: cores/xbox/xboxrecomp next to the program, else
    XBOXRECOMP_DIR, else the one tools/fetch_cores.py fetched."""
    kit = os.path.join(ROOT, 'cores', 'xbox', 'xboxrecomp')
    if os.path.exists(os.path.join(kit, 'CMakeLists.txt')):
        return kit
    dev = os.environ.get('XBOXRECOMP_DIR')
    if dev and os.path.exists(os.path.join(dev, 'CMakeLists.txt')):
        return dev
    fetch = os.path.join(TOOLS, 'fetch_cores.py')
    if os.path.exists(fetch):
        r = subprocess.run([sys.executable, fetch, '--print-dir', 'xboxrecomp'], capture_output=True, text=True)
        d = r.stdout.strip()
        if r.returncode == 0 and os.path.exists(os.path.join(d, 'CMakeLists.txt')):
            return d
    return None


def core_sources(console):
    """cores/<console>/ with its CMake project (the kit has them as the repository does)."""
    d = os.path.join(ROOT, 'cores', console)
    return d if os.path.exists(os.path.join(d, 'CMakeLists.txt')) else None


def kit_stamp():
    """The build kit's stamp (cores/kit_stamp.txt, written by the packaging), or ''."""
    p = os.path.join(ROOT, 'cores', 'kit_stamp.txt')
    if not os.path.exists(p):
        return ''
    with open(p, encoding='utf-8') as f:
        return f.read().strip()


def write_stamp(out, stamp):
    """<library>.stamp: the kit the library stands for (runtime/external.cpp External_Outdated)."""
    replace_text(out + '.stamp', stamp + '\n')


def write_kit_stamp(dest, parts):
    """cores/kit_stamp.txt for a package (tools/stage_build_kit.py): one SHA-256 over the files
    that make a game's library what it is (the cores' sources, the family interface, the Xbox
    recipes) and the toolkits' own stamps (their pinned commit and patches). A library built
    with another kit is "outdated" in the hub (runtime/external.cpp External_Outdated)."""
    h = hashlib.sha256()
    for rel, path in sorted(parts):
        h.update(rel.encode('utf-8') + b'\0')
        with open(path, 'rb') as f:
            h.update(f.read())
        h.update(b'\0')
    stamp = h.hexdigest()[:32]
    os.makedirs(os.path.join(dest, 'cores'), exist_ok=True)
    with open(os.path.join(dest, 'cores', 'kit_stamp.txt'), 'w', encoding='utf-8', newline='\n') as f:
        f.write(stamp + '\n')
    return stamp


# ---------------------------------------------------------------- the build
def fresh_build_dir(bld, src, compiler, toolchain=None):
    """The build folder of an earlier build is reused (only what changed is compiled again)
    unless CMake can't take it any more: made for another compiler path (the kit moved, or the
    compilers' names moved into the work folder) or for another source or build folder (the
    whole hub folder was moved: it is portable), or (toolchain: the CMake toolchain file, whose
    flags CMake takes only when it sets a folder up) with another version of the toolchain file
    (an update changed it). Then it goes, and the build starts afresh."""
    cache = os.path.join(bld, 'CMakeCache.txt')
    mark = os.path.join(bld, 'recomparch-toolchain.sha256')
    want_tc = ''
    if toolchain and os.path.isfile(toolchain):
        with open(toolchain, 'rb') as f:
            want_tc = hashlib.sha256(f.read()).hexdigest()
    if not os.path.exists(cache):
        if want_tc:
            os.makedirs(bld, exist_ok=True)
            with open(mark, 'w', encoding='utf-8') as f:
                f.write(want_tc + '\n')
        return
    if want_tc:
        # (a folder set up before the mark existed, with the same toolchain file path (below),
        # gets the mark and is kept: a phone's stopped build goes on)
        if not os.path.exists(mark):
            with open(mark, 'w', encoding='utf-8') as f:
                f.write(want_tc + '\n')
        with open(mark, encoding='utf-8') as f:
            have_tc = f.read().strip()
        if have_tc != want_tc:
            print(f'build_xbox_code: {bld} was set up with another toolchain file: building afresh', flush=True)
            shutil.rmtree(bld, ignore_errors=True)
            os.makedirs(bld, exist_ok=True)
            with open(mark, 'w', encoding='utf-8') as f:
                f.write(want_tc + '\n')
            return
    want = {'CMAKE_HOME_DIRECTORY': src, 'CMAKE_CACHEFILE_DIR': bld}
    # (with a toolchain file, which names the compiler (Android's NDK: then it isn't in the cache;
    # Windows: the MinGW-w64 one), the toolchain file's path is compared instead)
    want.update({'CMAKE_TOOLCHAIN_FILE': toolchain} if toolchain else {'CMAKE_C_COMPILER': compiler})
    have = {}
    with open(cache, encoding='utf-8', errors='replace') as f:
        for line in f:
            k, sep, v = line.partition('=')
            if sep and k.split(':')[0] in want:
                have[k.split(':')[0]] = v.strip()
    norm = lambda p: os.path.normcase(os.path.abspath(p.replace('/', os.sep))) if p else ''
    stale = [k for k, v in want.items() if norm(have.get(k, '')) != norm(v)]
    if stale:
        print(f'build_xbox_code: {bld} was set up for another {", ".join(stale)}: building afresh', flush=True)
        shutil.rmtree(bld, ignore_errors=True)
        if want_tc:
            os.makedirs(bld, exist_ok=True)
            with open(mark, 'w', encoding='utf-8') as f:
                f.write(want_tc + '\n')


CONFIGURED = 'recomparch-configure.json'   # <build folder>/: the configure command that set it up


def output_folder(work, console):
    """The folder CMake's project puts the finished library in (it is moved from there): beside the build
    folder, <work>/x360-out or xbox-out. With a "%" in the name of a folder above, inside the build
    folder instead: Ninja runs in the build folder and names what is inside it by a relative path, but
    gives the linker the full path of anything outside, and lld can't write to a path with a "%" in a
    folder's name (tools/build_game_dll.py run_linker says why). Not for everybody: the folder is part
    of the configure command, and another command makes every Xbox and Xbox 360 game a player has be
    built again whole (tools/xbox_code_inputs.py). No build ever ended well in a folder with a "%"."""
    if '%' in work:
        return os.path.join(work, f'{console}-build', 'out')
    return os.path.join(work, f'{console}-out')


def configure_again(bld, command):
    """Whether the build folder needs CMake's configure step: not when the same command already
    set it up (its CMakeCache.txt and build.ninja are there). Configuring again rewrites the game's
    project files (cores/x360/game.cmake: configure_file), which touches their folder, which ReXGlue's
    codegen step lists as an input: the codegen then runs again and rewrites the precompiled
    header, and every one of the game's sources is compiled again. A build that was stopped (a
    phone's, above all) would start over instead of going on. `cmake --build` still
    sets the folder up again by itself when CMake's own inputs changed (an update of the kit)."""
    try:
        with open(os.path.join(bld, CONFIGURED), encoding='utf-8') as f:
            same = json.load(f) == command
    except (OSError, ValueError):
        same = False
    return not (same and os.path.exists(os.path.join(bld, 'CMakeCache.txt')) and
                os.path.exists(os.path.join(bld, 'build.ninja')))


def configured(bld, command):
    with open(os.path.join(bld, CONFIGURED), 'w', encoding='utf-8') as f:
        json.dump(command, f)


GENERATED = 'recomparch-generated.sha256'   # <xbox-gen>/<game>/: what the last finished reading read


def generation_inputs(xbe, recipe_dir, toolkit, generate_py, calls=True):
    """One SHA-256 over everything the original Xbox's reading step (cores/xbox/generate.py, xboxrecomp's
    pipeline) reads: the installed default.xbe, the recipe's own files (recipe.json, the icall
    databases a first build starts from), the toolkit's Python pipeline (tools/**/*.py: a kit or
    patch update changes it), generate.py itself, and the indirect-call record the game leaves next
    to its default.xbe when played (icall_targets.dump, which the next reading merges in). calls=False:
    without that record, for the check after an update: having played the game changes nothing about
    whether its library fits the program."""
    h = hashlib.sha256()

    def add(path):
        h.update(os.path.basename(path).encode('utf-8') + b'\0')
        try:
            with open(path, 'rb') as f:
                for block in iter(lambda: f.read(1 << 20), b''):
                    h.update(block)
        except OSError:
            h.update(b'(missing)')
        h.update(b'\0')
    add(xbe)
    if calls:
        add(os.path.join(os.path.dirname(xbe), 'icall_targets.dump'))
    for name in sorted(os.listdir(recipe_dir)):
        if os.path.isfile(os.path.join(recipe_dir, name)):
            add(os.path.join(recipe_dir, name))
    for p in sorted(glob.glob(os.path.join(toolkit, 'tools', '**', '*.py'), recursive=True)):
        h.update(os.path.relpath(p, toolkit).replace('\\', '/').encode('utf-8'))
        add(p)
    add(generate_py)
    return h.hexdigest()


def drop_unread(out):
    """After the original Xbox's reading step finished (out: <xbox-gen>/<game>/), what nothing reads
    again goes: xboxrecomp's disassembly listings for people (pipeline/disasm/asm/*.asm: 54 MB for
    Sonic Riders; no step or build reads them) and the pipeline's own copy of default.xbe (the
    installed one stays; generate.py copies it again whenever it runs). The C (gen/), the icall
    databases and the pipeline's JSON (the next reading merges the game's indirect-call record
    with functions.json) stay, as a GameCube/Wii build keeps its generated code and analysis and
    nothing that isn't read. A developer running generate.py by hand keeps the listings."""
    listings = os.path.join(out, 'pipeline', 'disasm', 'asm')
    if os.path.isdir(listings):
        shutil.rmtree(listings, ignore_errors=True)
    xbe = os.path.join(out, 'default.xbe')
    if os.path.isfile(xbe):
        os.remove(xbe)


def generated_already(mark, want):
    """Whether the last reading finished (its mark is written only after generate.py succeeded)
    from the same inputs and its C is there: then it isn't run again."""
    try:
        with open(mark, encoding='utf-8') as f:
            same = f.read().strip() == want
    except OSError:
        return False
    gen = os.path.join(os.path.dirname(mark), 'gen')
    return same and os.path.isdir(gen) and any(n.endswith('.c') for n in os.listdir(gen))


def install_library(built, out):
    """Moves what the build made (built: the library in <work>/<console>-out/) to where the hub
    loads it (out: games/<Name>/game_code/<game>.dll), replaced in one step so a hub reading the
    old one never sees half a file. Moved, not copied: a GameCube/Wii build (tools/build_game_dll.py)
    links its library straight into game_code/ and keeps no second copy of it, and neither does
    this one now (an Xbox 360 library is ~39 MB). What the build keeps for a quicker rebuild
    (generated code, objects, the precompiled header) stays in the work folder, as GameCube/Wii's
    generated/ and objs/ do; only the finished library leaves it. CMake's next build of the
    folder finds its library gone and links it again from the kept objects (seconds; nothing is
    compiled for it). Another drive (a work folder the hub doesn't make): copied, then removed."""
    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
    tmp = out + '.new'
    try:
        os.replace(built, tmp)
    except OSError:
        shutil.copy2(built, tmp)
        os.remove(built)
    for attempt in range(50):
        try:
            os.replace(tmp, out)
            return
        except PermissionError:
            # (a reader holding the old file open for a moment on Windows)
            if attempt == 49:
                raise
            time.sleep(0.02)


def toolchain_files(llvm, mingw, android):
    """What compiles and links besides the files Ninja knows: clang, lld and ar, clang's runtime
    libraries, and the C / C++ libraries linked by name (Windows: the MinGW-w64 sysroot's; Android: the
    NDK's. Linux: the system's, shared libraries that keep their interface)."""
    from xbox_code_inputs import tree_files
    if android:
        import android_cores
        tc = android_cores.toolchain_root(ROOT)
        return [llvm, os.environ.get('RECOMP_LLD_DRIVER') or llvm] + tree_files(os.path.join(tc, 'lib')) + \
            tree_files(os.path.join(tc, 'sysroot', 'usr', 'lib'))
    files = [os.path.join(llvm, n + EXE) for n in (('clang', 'lld-link', 'llvm-ar') if WINDOWS else ('clang', 'ld.lld'))]
    for res in glob.glob(os.path.join(llvm, '..', 'lib', 'clang', '*', 'lib')):
        files += tree_files(res)
    return files + (tree_files(os.path.join(mingw, 'x86_64-w64-mingw32', 'lib')) if WINDOWS else [])


def forget(*paths):
    """Removes files a build step goes by, so that the step runs again."""
    for p in paths:
        if os.path.exists(p):
            os.remove(p)


class Build:
    def __init__(self, a):
        self.a = a
        self.step = 0
        self.steps = 1

    def progress(self, text, done=0, total=0):
        replace_text(self.a.progress, f'{self.step} {self.steps} {done} {total} {text}\n')

    def fail(self, text):
        if self.a.check:
            # (a check only answers whether to build: what stands in a build's way is the build's to say)
            return self.changed(1, text)
        print(f'build_xbox_code: FAILED: {text}', flush=True)
        replace_text(self.a.status, f'failed {text}\n')
        return 1

    def changed(self, count, why):
        """--check's answer when the game has to be built again; count: the files to compile."""
        print(f'build_xbox_code: changed: {why}', flush=True)
        replace_text(self.a.status, f"ok changed {count} This update changes the game's code: it is built again\n")
        return 0

    def unchanged(self, why):
        print(f'build_xbox_code: unchanged ({why})', flush=True)
        replace_text(self.a.status, "ok unchanged This update doesn't change the game's code: nothing to build\n")
        return 0

    def run(self, cmd, env, text, cwd=None):
        """A step's command, its output passed on line by line; Ninja's "[n/m]" counts become the
        progress. True when it worked."""
        print('>', ' '.join(f'"{c}"' if ' ' in c else c for c in cmd), flush=True)
        self.progress(text)
        p = subprocess.Popen(cmd, env=env, cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             text=True, encoding='utf-8', errors='replace', bufsize=1)
        last = 0.0
        for line in p.stdout:
            sys.stdout.write(line)
            m = re.match(r'\[(\d+)/(\d+)\]', line)
            if m and time.time() - last > 0.5:
                last = time.time()
                self.progress(text, int(m.group(1)), int(m.group(2)))
        sys.stdout.flush()
        return p.wait() == 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--game', help='the recipe folder name (recipes/x360/<game>, recipes/xbox/<game>)')
    ap.add_argument('--out', help='the library to write')
    ap.add_argument('--work', help="the build's own files (default: build/xbox-code/<game> next to the scripts)")
    ap.add_argument('--install', help='the folder holding the installed <release id>/ folder')
    ap.add_argument('--progress')
    ap.add_argument('--status')
    ap.add_argument('--jobs', type=int)
    ap.add_argument('--check', action='store_true')
    ap.add_argument('--if-changed', action='store_true')
    ap.add_argument('--find-tools', action='store_true', help='print what it would build with, then stop')
    a, _ = ap.parse_known_args(argv)   # (build_game_code.py's other options don't apply here)
    t0 = time.time()
    b = Build(a)

    sys.path.insert(0, TOOLS)
    import android_cores
    android = android_cores.is_android()
    if android:
        # the Android app (batch 12 stage 3): everything from the APK (tools/android_cores.py)
        env = android_cores.environment(ROOT, os.environ)
        missing = android_cores.prepare(ROOT)
        llvm = android_cores.program('llvm')
        tools = {'cmake': android_cores.program('cmake'), 'ninja': android_cores.program('ninja'),
                 'llvm': llvm, 'codegen': android_cores.program('rexglue'),
                 'ReXGlue SDK': find_rexglue_sdk(), 'NDK sysroot': android_cores.toolchain_root(ROOT)}
    elif WINDOWS:
        # everything from the kit (see the top): nothing installed, no Visual Studio
        env = clean_windows_env()
        llvm = find_llvm()
        tools = {'cmake': find_windows_tool('cmake'), 'ninja': find_windows_tool('ninja'),
                 'MinGW-w64 sysroot': find_mingw(), 'llvm': llvm,
                 'ReXGlue SDK': find_rexglue_sdk(), 'xboxrecomp': find_xboxrecomp()}
    else:
        # Linux: the system's C++ library, CMake and Ninja (NO_LINUX_TOOLS)
        env = dict(os.environ)
        llvm = find_llvm()
        tools = {'cmake': shutil.which('cmake'), 'ninja': shutil.which('ninja'),
                 'C++ library': find_cxx_headers(), 'llvm': llvm,
                 'ReXGlue SDK': find_rexglue_sdk(), 'xboxrecomp': find_xboxrecomp()}
    if a.find_tools:
        for k, v in tools.items():
            print(f'{k}: {v or "(not found)"}')
        print(f'kit stamp: {kit_stamp() or "(none: not a packaged kit)"}')
        if android:
            print('ready' if not missing else 'missing: ' + '; '.join(missing))
            return 0 if not missing else 1
        if not WINDOWS:
            return 0 if all(tools.values()) else 1
        return 0 if tools['cmake'] and tools['ninja'] and tools['MinGW-w64 sysroot'] and llvm else 1
    if not a.game or not a.out:
        ap.error('--game and --out are needed')
    recipe, recipe_dir = find_recipe(a.game)
    if not recipe or recipe.get('core') not in ('core_x360', 'core_xbox'):
        return b.fail(f'{a.game} is not an Xbox or Xbox 360 recipe')
    x360 = recipe['core'] == 'core_x360'
    console = 'x360' if x360 else 'xbox'
    out = os.path.abspath(a.out)
    stamp = kit_stamp()

    # --check / --if-changed: the library stands while it was built with this kit; built with another
    # one, it is looked at below (look), once it is known what a build would use
    look = a.check or a.if_changed
    if look:
        current = ''
        if os.path.exists(out + '.stamp'):
            with open(out + '.stamp', encoding='utf-8') as f:
                current = f.read().strip()
        if os.path.exists(out) and current == stamp:
            return b.unchanged('same kit stamp')
        if not current or not os.path.exists(out):
            # (no library, or one this program didn't build: nothing to compare)
            look = False
            if a.check:
                return b.changed(1, 'no library built here')

    if android:
        if not x360:
            # (a hook for the original Xbox's Android batch: its generate.py step and cores/xbox
            # CMake project would run here like the Xbox 360's below, with xboxrecomp's POSIX
            # runtime; DESIGN.md batch 12 stage 3)
            return b.fail("the original Xbox isn't built on Android yet (only Xbox 360 games are)")
        if missing:
            return b.fail("this app's build kit is incomplete for Xbox 360 games (an APK without the Xbox 360 "
                          'build kit?): missing ' + '; '.join(missing))
    elif WINDOWS:
        missing = [k for k in ('cmake', 'ninja', 'MinGW-w64 sysroot') if not tools[k]]
        if missing:
            return b.fail(NO_KIT + f' (missing: {", ".join(missing)})')
    elif sys.platform.startswith('linux'):
        # (the original Xbox's code is C: of the g++ package it needs the C library's headers and
        # start files, which come with it)
        missing = [k for k in ('cmake', 'ninja', 'C++ library') if not tools[k]]
        if missing:
            return b.fail(NO_LINUX_TOOLS + f' (missing: {", ".join(missing)})')
    else:
        return b.fail('Xbox and Xbox 360 games are built on Windows and Linux (Android builds them in its own app)')
    if not llvm:
        return b.fail(f'the kit\'s clang is missing (tools/llvm/bin/clang{EXE})')
    src = core_sources(console)
    if not src:
        return b.fail(f'the kit has no cores/{console}/ sources')

    work = os.path.abspath(a.work) if a.work else os.path.join(ROOT, 'build', 'xbox-code', a.game)
    os.makedirs(work, exist_ok=True)
    install = os.path.abspath(a.install) if a.install else os.path.join(os.path.dirname(work), 'game')
    if not os.path.isdir(install):
        install = os.path.join(ROOT, 'game')
    exe_name = 'default.xex' if x360 else 'default.xbe'
    release = next((r for r in recipe.get('releases', []) if os.path.exists(os.path.join(install, r['id'], exe_name))), None)
    if not release:
        return b.fail(f'no installed release of {recipe["title"]} in {install} (<release id>/{exe_name})')
    if android:
        # (a phone: as many compiles at once as its memory allows, android_cores.jobs)
        jobs = a.jobs or android_cores.jobs()
        bins, gnu_flags, cl_flags = os.path.join(android_cores.toolchain_root(ROOT), 'bin'), [], []
    else:
        jobs = a.jobs or os.cpu_count() or 4
        bins, gnu_flags, cl_flags = compiler_names(llvm, work)
    env = dict(env)
    env['PATH'] = bins + os.pathsep + env.get('PATH', env.get('Path', ''))
    # ReXGlue's codegen tool opens a log when it starts, by default in logs/ next to itself, which is in
    # the kit. (Its --log-file is another, second log, and doesn't stop that one.) Its settings can be
    # given as environment variables: app.root, the folder for everything it writes by itself.
    env['REX_APP_ROOT'] = os.path.join(work, 'rexglue')
    cmake, ninja = tools['cmake'], tools['ninja']
    app = recipe['app_name']
    # (Linux: <program's name>_family/recomparch_x360.so, cores/x360/templates/CMakeLists.txt.in;
    # Android and Windows: <program's name>/)
    built_dir = os.path.join(output_folder(work, console), app if WINDOWS or android else app + '_family')
    built = os.path.join(built_dir, f'recomparch_{console}' + ('.dll' if WINDOWS else '.so'))
    print(f'build_xbox_code: {recipe["title"]} ({release["name"]}, {release["id"]}) with '
          f'{tools.get("MinGW-w64 sysroot") or ("the NDK sysroot of the kit" if android else "the system C++ library")}, '
          f'clang from {llvm}, '
          f'{jobs} jobs; work folder {work}', flush=True)

    fwd = lambda p: p.replace('\\', '/')
    common = ['-G', 'Ninja', f'-DCMAKE_MAKE_PROGRAM={fwd(ninja)}', '-DCMAKE_BUILD_TYPE=Release',
              '-DRECOMP_CORE_PLAYER_BUILD=ON', f'-DRECOMP_GAMES={a.game}',
              f'-DRECOMP_GAME_INSTALL_DIR={fwd(install)}']
    mingw = []
    toolchain = None
    from xbox_code_inputs import Inputs
    core_out = {'sdk', 'xboxrecomp', 'patches', 'selftest'}   # (not sources of a game's library)
    name_roots = [(src, core_out, ()), (recipe_dir, (), ()), (os.path.join(ROOT, 'runtime', 'family'), (), ('.h',))]
    if android:
        name_roots.append((os.path.join(android_cores.toolchain_root(ROOT), 'sysroot', 'usr', 'include'), (), ()))
    elif WINDOWS:
        name_roots.append((os.path.join(tools['MinGW-w64 sysroot'], 'include'), (), ()))
    about = dict(root=ROOT, work=work, out=out, ninja=ninja, env=env, kit=stamp, install=install,
                 cmake_file=os.path.join(src, 'CMakeLists.txt'),
                 own_files=[os.path.join(recipe_dir, n) for n in os.listdir(recipe_dir)
                            if os.path.isfile(os.path.join(recipe_dir, n))],
                 toolchain=toolchain_files(llvm, tools.get('MinGW-w64 sysroot'), android))

    def settle(inputs, regenerate):
        """--check / --if-changed with a library of another kit: 0 when that is the end of it (it stands,
        or --check has its answer), None to go on and build."""
        same, count, why = inputs.check(regenerate)
        if same:
            write_stamp(out, stamp)
            return b.unchanged(why)
        if a.check:
            return b.changed(count, why)
        print(f'build_xbox_code: changed: {why}', flush=True)
        return None

    if WINDOWS:
        # the MinGW-w64 build (cmake/llvm-mingw-toolchain.cmake): the kit's clang under the names
        # it needs in <work>/llvm/bin (compiler_names), clang's resource folder in the kit
        res = sorted(glob.glob(os.path.join(llvm, '..', 'lib', 'clang', '*')))
        toolchain = os.path.join(src, '..', '..', 'cmake', 'llvm-mingw-toolchain.cmake')
        if not os.path.exists(toolchain):
            return b.fail(NO_KIT + ' (missing: cmake/llvm-mingw-toolchain.cmake)')
        toolchain = os.path.abspath(toolchain)
        mingw = [f'-DCMAKE_TOOLCHAIN_FILE={fwd(toolchain)}',
                 f'-DRECOMP_LLVM_DIR={fwd(os.path.dirname(bins))}',
                 f'-DRECOMP_MINGW_DIR={fwd(tools["MinGW-w64 sysroot"])}'] + (
                 [f'-DRECOMP_CLANG_RESOURCE_DIR={fwd(os.path.abspath(res[-1]))}'] if res else [])
    if x360:
        sdk = tools['ReXGlue SDK']
        if not sdk:
            return b.fail('the kit has no ReXGlue SDK (cores/x360/lib/cmake/rexglue)')
        b.steps = 2
        bld = os.path.join(work, 'x360-build')
        if android:
            # the NDK's toolchain file (clang, lld, the sysroot, its flags) as the PC's cross build
            # uses it, ReXGlue's codegen tool built for Android (tools/android_cores.py)
            tool_args = android_cores.cmake_args(ROOT)
        elif WINDOWS:
            # (ReXGlue's release flags, -march=x86-64-v2, as its SDK in the kit was built)
            tool_args = mingw + ['-DRECOMP_MINGW_FLAGS=-march=x86-64-v2']
        else:
            tool_args = [
                f'-DCMAKE_C_COMPILER={fwd(os.path.join(bins, "clang" + EXE))}',
                f'-DCMAKE_CXX_COMPILER={fwd(os.path.join(bins, "clang++" + EXE))}',
                '-DCMAKE_C_FLAGS=' + ' '.join(['-march=x86-64-v2'] + gnu_flags),
                '-DCMAKE_CXX_FLAGS=' + ' '.join(['-march=x86-64-v2'] + gnu_flags),
                '-DCMAKE_EXE_LINKER_FLAGS=-fuse-ld=lld', '-DCMAKE_SHARED_LINKER_FLAGS=-fuse-ld=lld',
                '-DCMAKE_MODULE_LINKER_FLAGS=-fuse-ld=lld']
        configure = [cmake, '-S', src, '-B', bld] + common + tool_args + [
            f'-DREXSDK_PREFIX={fwd(sdk)}', f'-DRECOMP_X360_OUT_DIR={fwd(output_folder(work, "x360"))}']
        if not WINDOWS and not android:
            # (ReXGlue looks for ld.lld for its Linux links: the kit's) and the library's run
            # path to the SDK's .so files, relative to where the hub will have it (games/<Name>/
            # game_code/ in the program's folder, where cores/x360/sdk/ is): cores/x360 template
            # CMakeLists.txt.in, RECOMP_X360_FAMILY_RPATH
            configure += [f'-DREXGLUE_LLD={fwd(os.path.join(bins, "ld.lld"))}',
                          '-DRECOMP_X360_FAMILY_RPATH=$ORIGIN/' + fwd(os.path.relpath(os.path.join(sdk, 'lib'), os.path.dirname(out)))]
        # the generated code, and what it is made from: ReXGlue's codegen tool with its libraries, the
        # game's executable (its settings, the manifest, come from the recipe and a template, which are
        # files of the build like any other)
        proj = os.path.join(bld, 'games', a.game)
        gen_dir = os.path.join(proj, 'generated', 'default')
        codegen = tools.get('codegen') or os.path.join(sdk, 'bin', 'rexglue' + EXE)
        codegen_stamps = [os.path.join(gen_dir, n) for n in ('codegen.stamp', 'codegen.build.stamp')]
        sdk_libs = [p for p in glob.glob(os.path.join(sdk, 'bin', '*')) + glob.glob(os.path.join(sdk, 'lib', '*.so*'))
                    if os.path.isfile(p) and p.lower().endswith(('.dll', '.exe', '.so'))]
        inputs = Inputs(bld=bld, gen_dir=gen_dir, configure=configure, generated_skip=('codegen.stamp', 'codegen.build.stamp'),
                        source_files=[codegen, os.path.join(install, release['id'], exe_name)] + sdk_libs,
                        name_roots=name_roots + [(os.path.join(sdk, 'include'), (), ())], **about)

        def codegen_again():
            # (the tool skips a game whose stamp names the same inputs and SDK version; a new build of the
            # same version isn't in there, so its stamps go first. It leaves unchanged files alone.)
            forget(*codegen_stamps)
            b.step = 1
            return b.run([codegen, 'codegen', os.path.join(proj, app + '_manifest.toml'),
                          '--depfile', os.path.join(work, 'codegen-check.d')], env, "Making the game's code again to compare it", cwd=proj)
        if look and (done := settle(inputs, codegen_again)) is not None:
            return done
        inputs.before_build(lambda: forget(*codegen_stamps), lambda: forget(os.path.join(bld, CONFIGURED)))
        fresh_build_dir(bld, src, os.path.join(bins, 'clang' + EXE),
                        android_cores.toolchain_file(ROOT).replace('\\', '/') if android else toolchain)
        compile_text = ("Turning the game's code into this phone's code and compiling it" if android else
                        "Turning the game's code into PC code and compiling it")
        b.step = 1
        skipped = not configure_again(bld, configure)
        if skipped:
            print('build_xbox_code: the build folder is set up as this build asks: not set up again', flush=True)
        elif not b.run(configure, env, 'Setting up the build'):
            return b.fail('setting up the build failed (see the log)')
        else:
            configured(bld, configure)
        b.step = 2
        # (a phone build takes a while: Ninja keeps what is compiled, so a build that was stopped,
        # or ended with the app, goes on from there the next time)
        ok = b.run([cmake, '--build', bld, '-j', str(jobs)], env, compile_text)
        if not ok and skipped:
            # (something in the folder that only the configure step makes went missing: once more
            # with it, before calling it a failure)
            print('build_xbox_code: the build failed in a folder not set up again: setting it up and building once more',
                  flush=True)
            b.step = 1
            if not b.run(configure, env, 'Setting up the build'):
                return b.fail('setting up the build failed (see the log)')
            configured(bld, configure)
            b.step = 2
            ok = b.run([cmake, '--build', bld, '-j', str(jobs)], env, compile_text)
        if not ok:
            return b.fail('compiling the game\'s code failed (see the log)')
    else:
        toolkit = tools['xboxrecomp']
        if not toolkit:
            return b.fail('the kit has no xboxrecomp toolkit (cores/xbox/xboxrecomp)')
        b.steps = 3
        gen_root = os.path.join(work, 'xbox-gen')
        b.step = 1
        gen = [sys.executable, os.path.join(src, 'generate.py'), a.game, '--toolkit', toolkit,
               '--xbe', os.path.join(install, release['id'], 'default.xbe'), '--out-root', gen_root]
        # (as a GameCube/Wii build analyses the game again only when what it reads changed,
        # tools/build_generated.py: the pipeline takes one to three minutes for Sonic Riders and
        # comes out the same from the same inputs, so a rebuild or a stopped build skips it)
        xbe = os.path.join(install, release['id'], 'default.xbe')
        mark = os.path.join(gen_root, a.game, GENERATED)
        want = generation_inputs(xbe, recipe_dir, toolkit, os.path.join(src, 'generate.py'))

        def read_again():
            forget(mark)   # (a run stopped half way must not count as done)
            # (UTF-8 output: the pipeline prints arrows and the like, which a redirected Windows
            # console's code page can't encode, and it stopped on the first one)
            gen_env = {**os.environ, 'PYTHONUTF8': '1', 'PYTHONIOENCODING': 'utf-8'}
            if not WINDOWS and os.path.isdir(os.path.join(ROOT, 'python', 'capstone')):
                # (the kit's disassembler package, python/capstone/: Windows' embeddable Python finds
                # it there by its ._pth file, this one is told)
                gen_env['PYTHONPATH'] = os.path.join(ROOT, 'python')
            if not b.run(gen, gen_env, "Reading the game's code"):
                return False
            drop_unread(os.path.join(gen_root, a.game))
            replace_text(mark, want + '\n')
            return True
        bld = os.path.join(work, 'xbox-build')
        tool_args = mingw if WINDOWS else [
            f'-DCMAKE_C_COMPILER={os.path.join(bins, "clang")}', f'-DCMAKE_CXX_COMPILER={os.path.join(bins, "clang++")}',
            '-DCMAKE_C_FLAGS=' + ' '.join(gnu_flags), '-DCMAKE_CXX_FLAGS=' + ' '.join(gnu_flags),
            '-DCMAKE_EXE_LINKER_FLAGS=-fuse-ld=lld', '-DCMAKE_SHARED_LINKER_FLAGS=-fuse-ld=lld']
        configure = [cmake, '-S', src, '-B', bld] + common + tool_args + [
            f'-DXBOXRECOMP_DIR={fwd(toolkit)}', f'-DRECOMP_XBOX_GEN_ROOT={fwd(gen_root)}',
            f'-DRECOMP_XBOX_OUT_DIR={fwd(output_folder(work, "xbox"))}']
        inputs = Inputs(bld=bld, gen_dir=os.path.join(gen_root, a.game, 'gen'), configure=configure,
                        source=generation_inputs(xbe, recipe_dir, toolkit, os.path.join(src, 'generate.py'), calls=False),
                        name_roots=name_roots + [(toolkit, ('tools', 'docs', 'cases', '.git'), ())], **about)
        if look and (done := settle(inputs, read_again)) is not None:
            return done
        # (the reading step's own mark says by content whether it has to run: nothing to forget)
        inputs.before_build(lambda: None, lambda: forget(os.path.join(bld, CONFIGURED)))
        if generated_already(mark, want):
            print('build_xbox_code: the game\'s code was read from these same files before: not read again', flush=True)
        elif not read_again():
            return b.fail('reading the game\'s code failed (see the log)')
        fresh_build_dir(bld, src, os.path.join(bins, 'clang' + EXE), toolchain)
        # (as the Xbox 360 build above: a folder the same command set up isn't set up again, and
        # generate.py leaves the files it wrote the same as before untouched, so Ninja compiles
        # only what changed or was left: a stopped build goes on, as a GameCube/Wii one does)
        b.step = 2
        skipped = not configure_again(bld, configure)
        if skipped:
            print('build_xbox_code: the build folder is set up as this build asks: not set up again', flush=True)
        elif not b.run(configure, env, 'Setting up the build'):
            return b.fail('setting up the build failed (see the log)')
        else:
            configured(bld, configure)
        b.step = 3
        ok = b.run([cmake, '--build', bld, '-j', str(jobs)], env, "Compiling the game's code")
        if not ok and skipped:
            print('build_xbox_code: the build failed in a folder not set up again: setting it up and building once more',
                  flush=True)
            b.step = 2
            if not b.run(configure, env, 'Setting up the build'):
                return b.fail('setting up the build failed (see the log)')
            configured(bld, configure)
            b.step = 3
            ok = b.run([cmake, '--build', bld, '-j', str(jobs)], env, "Compiling the game's code")
        if not ok:
            return b.fail('compiling the game\'s code failed (see the log)')
    if not os.path.exists(built):
        return b.fail(f'the build made no {built}')

    # the library, MOVED to where the hub loads it (as a GameCube/Wii build links its library
    # straight into games/<Name>/game_code/ and keeps no other copy of it)
    install_library(built, out)
    pdb = os.path.splitext(built)[0] + '.pdb'
    if os.path.exists(pdb):
        install_library(pdb, os.path.splitext(out)[0] + '.pdb')
    # its picture for the game list (the game's title picture; when the game has none that can be
    # read, the picture an earlier build made stays, and without one it is a plain grey disc)
    icon_dir, picture = os.path.join(work, 'icon'), os.path.splitext(out)[0] + '.png'
    r = subprocess.run([sys.executable, os.path.join(TOOLS, 'game_icon.py'), os.path.join(install, release['id']), icon_dir,
                        *([] if os.path.exists(picture) else ['--or-placeholder'])], capture_output=True, text=True)
    if r.returncode == 0 and os.path.exists(os.path.join(icon_dir, 'icon.png')):
        install_library(os.path.join(icon_dir, 'icon.png'), picture)
    else:
        print(f'build_xbox_code: no picture from the game ({r.stderr.strip() or r.stdout.strip()})', flush=True)
    if not inputs.record():
        print('build_xbox_code: no record of what this was built from (it is built again after the next update)', flush=True)
    write_stamp(out, stamp)
    replace_text(a.status, f"ok Built the game's library in {time.time() - t0:.0f} s\n")
    print(f'build_xbox_code: done in {time.time() - t0:.0f} s: {out}', flush=True)
    return 0


if __name__ == '__main__':
    sys.exit(main())
