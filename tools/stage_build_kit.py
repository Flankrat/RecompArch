#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Puts what a player's PC needs to build the game's code next to the program (which holds
none; the launcher builds it from the player's own disc), so nothing has to be installed:

  <app>/tools/*.py         the build scripts the program starts (PROGRAM_SCRIPTS) and those they use:
                           tools/build_generated.py makes the C++ from the installed disc,
                           tools/build_game_dll.py compiles it
  <app>/tools/data/        what they read (KIT_DATA): Dolphin's signature database, totaldb.dsy, which
                           names an experimental game's SDK functions (tools/new_game.py --local)
  <app>/runtime/           only what a game's code is compiled against (RUNTIME_SOURCES and the
                           headers those include) and what the scripts read (RUNTIME_READ). The rest
                           of the runtime is compiled into the program already: a player's PC never
                           compiles it, so it isn't in the kit. override_names.txt lists the names of
                           the functions the program replaces (PPC_OVERRIDE), which the scripts
                           would otherwise look up in those sources (tools/code_stamp.py)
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
                           from xemu LGPL-2.1-or-later): the files cores/xbox/toolkit-files.txt names;
                           in vulkan-headers/ Khronos' Vulkan headers (Apache-2.0) for the graphics-card
                           renderer, from the program's build (<build>/_deps/vulkan_headers-src)
  <app>/python/capstone/   the disassembler xboxrecomp's pipeline uses (BSD-3-Clause), from a
                           Python on this PC that has it (pip install capstone)
  <app>/cores/kit_stamp.txt  one hash over all of it (tools/build_xbox_code.py write_kit_stamp):
                           a game's library built with another kit is "outdated" in the hub
  <app>/tools/mingw/, tools/cmake/, tools/ninja/, tools/llvm/bin/llvm-ar.exe, compiler-rt's
                           builtins in tools/llvm/lib/clang/<v>/lib/windows/, cmake/llvm-mingw-
                           toolchain.cmake: what the cores' code is built with, for x86_64-w64-mingw32
                           (MinGW-w64 headers and import libraries, LLVM's libc++ / libunwind,
                           DirectX-Headers, CMake, Ninja; tools/fetch_toolchain.py stage_mingw_kit).
                           All of it may be shipped, so the player installs nothing (no Visual Studio:
                           its C++ library and the Windows SDK may not be shipped, and aren't used)
  <app>/licenses/          rexglue/ (with SOURCE.txt), xboxrecomp-LICENSE.txt, xboxrecomp-LGPL-2.1.txt (xemu's
                           APU), xboxrecomp-ADPCM-XQ.txt, capstone-LICENSE.txt, RecompArch-cores-x360/xbox-LICENSE.txt, mingw-w64/,
                           llvm-mingw-LICENSE.txt, DirectX-Headers-LICENSE.txt, cmake/, ninja-LICENSE.txt,
                           README-build-kit.txt

--cores-build with --platform linux (tools/package_linux_hub.sh): the same without the MinGW-w64
toolchain, CMake and Ninja: cores/x360/ with sdk/ (ReXGlue's SDK as the Linux build made
it: lib/ with its .so files and static libraries, bin/rexglue, include/, licenses/), its licences
and the kit's stamp over them; cores/xbox/ with the patched xboxrecomp source, and capstone. The
player's PC needs CMake, Ninja and a C++ library (the g++ package) for the build (tools/build_xbox_code.py);
Windows players need nothing (the kit brings it all, above).

--cores-build with --platform android (tools/package_android.sh -x; batch 12 stage 3): the Xbox 360 part
the phone builds a game's library with (tools/android_cores.py): cores/x360/ with sdk/ (ReXGlue's SDK as the
Android build made it, without bin/rexglue and lib/*.so: those are in the APK's native library folder,
listed in sdk/native-libs.txt), cores/x360/kit-files.txt (what the kit has there: the app removes only
that before it unpacks a newer kit), ndk/ (--ndk: the NDK's CMake toolchain files, its arm64 sysroot
headers, the Android 13 link stubs, clang's runtime libraries, and the kit clang's headers, in the NDK's
own layout), cmake/ (--android-toolchain: CMake's modules) and their licences.

Usage:
  python tools/stage_build_kit.py --dest <app folder> [--app RecompArch_Brawl] [--platform windows|linux|android]
      [--cores-build <the program's build folder, with cores/rexglue-install>]
      [--ndk <NDK> --android-toolchain <tools/build_android_toolchain.sh output>]   (android with --cores-build)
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
import build_lifter  # noqa: E402
import build_rom_code  # noqa: E402
import code_stamp  # noqa: E402  (the kit's file list, KIT_LIST)
import fetch_toolchain  # noqa: E402


def tracked(*paths):
    """The files git tracks under paths (repository-relative, '/' separated)."""
    out = subprocess.run(['git', 'ls-files', '-z', '--', *paths], cwd=REPO, capture_output=True, check=True).stdout
    return [p for p in out.decode('utf-8').split('\0') if p]


# ---- What goes in: a list, not "everything but". A new file of the runtime stays out unless a game's
# code is compiled with it.

# The scripts the program starts (runtime/cpu/game_build.cpp); what they import or run comes with them
PROGRAM_SCRIPTS = ('build_game_code', 'build_rom_code', 'hot_entry', 'mod_release')
# (tools/build_xbox_code.py names it for a developer's checkout; the kit has what it fetches)
NOT_SHIPPED = ('fetch_cores',)
# the data files the scripts read (tools/data/README.md says where each is from)
KIT_DATA = tuple('tools/data/' + n for n in ('README.md', 'dolphin_options.json', 'dolphin_patches.json',
                                             'sdk_lib_refs.json', 'sdk_refs.json', 'totaldb.dsy'))
# What a game's code is compiled with, and the folders an #include is looked for in:
#   a GameCube / Wii game's library (tools/build_game_dll.py), a piece of one (tools/hot_entry.py), the
#   processor's check, and what a code mod's hook includes
#   recompiled DSP microcode in such a library (tools/dsp_recomp.py --freestanding)
#   an Xbox or Xbox 360 game's library: the interface between it and the program
RUNTIME_SOURCES = (
    (('runtime/cpu/ppc_context.h', 'runtime/cpu/game_dll_support.cpp', 'runtime/cpu/hot_dll_support.cpp',
      'runtime/cpu/cpu_fma3.h', 'runtime/cpu/recomp_hooks.h'), ('runtime/cpu', 'runtime')),
    (('runtime/audio/dsp_lle/aot/dll_shim/dsp_dll_interp.h', 'runtime/audio/dsp_lle/aot/dsp_aot_view.h'),
     ('runtime/audio/dsp_lle/aot/dll_shim', 'runtime/audio/dsp_lle', 'runtime/cpu', 'runtime')),
    (('runtime/family/family.h',), ('runtime/family',)),
)
# What the scripts read as text: Dolphin's settings per game (tools/recomp.py dolphin_needs) and the DSP
# interpreter's instruction tables (tools/dsp_recomp.py load_tables)
RUNTIME_READ = ('runtime/dolphin_game_flags.inc', 'runtime/audio/dsp_lle/Core/DSP/DSPTables.cpp',
                'runtime/audio/dsp_lle/Core/DSP/Interpreter/DSPIntTables.cpp')

# Code that decrypts or handles keys is compiled into the program where it is needed and never into a
# game's library, so none belongs in the kit, whatever its file is called. It is known by what the code
# does (comments don't count): it calls or defines something that decrypts, works with the program's key
# files, uses a processor's AES instructions, or holds a cipher's tables. A telling file name is enough by itself, too.
KEY_CODE = re.compile(r'\w*(?:decrypt|encrypt|decipher|encipher|rijndael|npdrm)\w*|\b\w*_?AES(?![a-z])\w*|\baes\w*\s*\(|\bkirk_\w+'
                      r'|\w*aes(?:enc|dec|imc|keygen)\w*|\bvaes\w+|\w+_aes_\w+'
                      r'|\w*PlayerKey\w*|\bWiiKey\w*|\bKeySetup\w*|\w*(?:KEY_SLOT|KeySlot|key_slot|player_key|title_key|common_key'
                      r'|TitleKey|CommonKey)\w*', re.A)
KEY_CODE_ANY_CASE = re.compile(r'\b\w*(?:decrypt|encrypt|decipher|encipher|rijndael|npdrm)\w*', re.I | re.A)
# the starts of AES's tables: the substitution, its inverse, and both combined with the column step
CIPHER_TABLES = ((0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b), (0x52, 0x09, 0x6a, 0xd5, 0x30, 0x36), (0xc66363a5, 0xf87c7c84),
                 (0xa56363c6, 0x847c7cf8), (0x51f4a750, 0x7e416553), (0x50a7f451, 0x5365417e))
NUMBER = re.compile(r'\b(?:0[xX]([0-9a-fA-F]{1,8})|(\d{1,10}))[uUlL]*\b')
# what isn't code: comments, and in a script the texts it shows
COMMENT = {'py': re.compile(r'''"""[\s\S]*?"""|'(?:[^'\\\n]|\\.)*'|"(?:[^"\\\n]|\\.)*"|#[^\n]*'''),
           'c': re.compile(r'/\*[\s\S]*?\*/|//[^\n]*')}
CODE = ('.h', '.hpp', '.c', '.cc', '.cpp', '.inc', '.inl', '.in', '.py')   # (the rest: lists of names, settings, texts)
KEY_NAME = re.compile(r'crypt|npdrm|kirk|chnnlsv|(^|[/_.-])aes|rijndael|_plain\.|slots\.inc'
                      r'|key_(names|slots|setup|session|switch)|(player|wii|console|title|common)_?keys?(\b|_)', re.I)


def key_code(rel, text):
    """Why a file must not be in the kit (it decrypts or handles keys), or None. text: its contents."""
    if KEY_NAME.search(rel):
        return 'its name'
    if not rel.endswith(CODE):
        return None
    code = COMMENT['py' if rel.endswith('.py') else 'c'].sub(' ', text)
    m = KEY_CODE.search(code) or KEY_CODE_ANY_CASE.search(code)
    if m:
        return f'"{m.group().strip()}" in its code'
    numbers = ',' + ','.join(str(int(x, 16) if x else int(d)) for x, d in NUMBER.findall(code)) + ','
    if any(',' + ','.join(map(str, table)) + ',' in numbers for table in CIPHER_TABLES):
        return 'a table of the AES cipher'
    return None


def refuse_key_code(files, root=REPO):
    """Ends the packaging when a file for the kit decrypts or handles keys."""
    for rel in files:
        with open(os.path.join(root, *rel.split('/')), encoding='utf-8', errors='replace') as f:
            why = key_code(rel, f.read())
        if why:
            sys.exit(f'stage_build_kit: {rel} would be in the kit, but it decrypts or handles keys ({why})')


def kit_scripts():
    """The tools/*.py of the kit: PROGRAM_SCRIPTS and the scripts those import or run."""
    names = {p[len('tools/'):-len('.py')] for p in tracked('tools') if p.count('/') == 1 and p.endswith('.py')} - set(NOT_SHIPPED)
    seen, todo = set(), list(PROGRAM_SCRIPTS)
    while todo:
        n = todo.pop()
        if n not in seen:
            seen.add(n)
            todo.extend(code_stamp._script_deps(os.path.join(TOOLS, n + '.py'), names) - seen)
    return sorted(f'tools/{n}.py' for n in seen)


def with_includes(sources, folders, known):
    """sources and every project file they include, and those in turn. known: the files there are."""
    seen, todo = set(), list(sources)
    while todo:
        rel = todo.pop()
        if rel in seen:
            continue
        seen.add(rel)
        with open(os.path.join(REPO, *rel.split('/')), encoding='utf-8') as f:
            names = re.findall(r'^\s*#\s*include\s*"([^"]+)"', f.read(), re.M)
        for name in names:
            for folder in (os.path.dirname(rel), *folders):
                path = os.path.normpath(os.path.join(folder, name)).replace('\\', '/')
                if path in known:
                    todo.append(path)
                    break
            else:
                sys.exit(f'stage_build_kit: {rel} includes {name}, which is not in {", ".join(folders)} (RUNTIME_SOURCES)')
    return seen


def kit_files():
    """The project files the kit holds."""
    files = kit_scripts() + list(KIT_DATA)
    runtime = set(tracked('runtime'))
    needed = set(RUNTIME_READ)
    for sources, folders in RUNTIME_SOURCES:
        needed |= with_includes(sources, folders, runtime)
    files += sorted(needed)
    # what the small consoles' games are built with (their recompilers are in tools/<console>/)
    files += [p for p in tracked(*build_rom_code.kit_files()) if p not in files]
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


# the NDK's sysroot headers of the other ABIs (the phone builds arm64-v8a only)
OTHER_ABIS = ('arm-linux-androideabi', 'i686-linux-android', 'x86_64-linux-android', 'riscv64-linux-android')


def stage_android_build_tools(dest, ndk, android_toolchain, stamp_parts):
    """Android (tools/package_android.sh -x): what the phone builds an Xbox 360 game's library with
    besides the programs in the APK (tools/android_cores.py): the NDK's parts in its own layout in
    ndk/, and CMake's modules in cmake/. Returns the number of files."""
    import android_cores
    if not ndk or not os.path.exists(os.path.join(ndk, 'source.properties')):
        sys.exit('stage_build_kit: --ndk <the NDK the app was built with> is needed for the Android Xbox 360 kit')
    if not android_toolchain or not os.path.exists(os.path.join(android_toolchain, 'cmake-root', 'Modules', 'CMake.cmake')):
        sys.exit('stage_build_kit: --android-toolchain <tools/build_android_toolchain.sh output, with cmake-root/> is needed')
    n = 0
    nd = os.path.join(dest, 'ndk')
    host = os.path.join(ndk, 'toolchains', 'llvm', 'prebuilt', android_cores.HOST_TAG)
    # the NDK's CMake toolchain file and what it reads, and its notices
    for rel in ('source.properties', 'NOTICE', 'NOTICE.toolchain'):
        copy_file(os.path.join(ndk, rel), os.path.join(nd, rel))
        n += 1
    stamp_parts.append(('ndk/source.properties', os.path.join(ndk, 'source.properties')))
    stamp_parts.append(('tools/android_cores.py', os.path.join(TOOLS, 'android_cores.py')))
    for top in ('build/cmake', 'meta'):
        for root, dirs, files in os.walk(os.path.join(ndk, *top.split('/'))):
            for f in files:
                src = os.path.join(root, f)
                copy_file(src, os.path.join(nd, os.path.relpath(src, ndk)))
                n += 1
    # the sysroot: Bionic's, Linux's and libc++'s headers (arm64's), the link stubs and start files
    # of the app's Android version (libc++_shared.so itself is the APK's, linked in by the app)
    sysroot = os.path.join(host, 'sysroot')
    inc = os.path.join(sysroot, 'usr', 'include')
    for root, dirs, files in os.walk(inc):
        if root == inc:
            dirs[:] = [d for d in dirs if d not in OTHER_ABIS]
        for f in files:
            src = os.path.join(root, f)
            copy_file(src, os.path.join(nd, os.path.relpath(src, ndk)))
            n += 1
    lib = os.path.join(sysroot, 'usr', 'lib', 'aarch64-linux-android', str(android_cores.API))
    for f in os.listdir(lib):
        copy_file(os.path.join(lib, f), os.path.join(nd, os.path.relpath(os.path.join(lib, f), ndk)))
        n += 1
    # clang's runtime libraries the NDK's clang links in (compiler-rt's builtins, libunwind, and
    # libatomic, which the NDK's CMake flags name), where the kit's clang looks for them:
    # lib/clang/<its major version>/lib/linux/
    res = sorted(glob.glob(os.path.join(host, 'lib', 'clang', '*', 'lib', 'linux')))
    if not res:
        sys.exit(f'stage_build_kit: no clang runtime libraries in {host}/lib/clang')
    major = fetch_toolchain.LLVM_VERSION.split('.')[0]
    to = os.path.join(nd, 'toolchains', 'llvm', 'prebuilt', android_cores.HOST_TAG, 'lib', 'clang', major, 'lib', 'linux')
    for rel in ('libclang_rt.builtins-aarch64-android.a', 'aarch64/libunwind.a', 'aarch64/libatomic.a'):
        copy_file(os.path.join(res[-1], *rel.split('/')), os.path.join(to, *rel.split('/')))
        n += 1
    # and the kit's clang's own headers beside them (lib/clang/<major>/include; the same files as
    # the kit's llvm/include, which the GameCube/Wii builds use)
    hdr = os.path.join(android_toolchain, 'include')
    for root, dirs, files in os.walk(hdr):
        for f in files:
            src = os.path.join(root, f)
            copy_file(src, os.path.join(os.path.dirname(os.path.dirname(to)), 'include', os.path.relpath(src, hdr)))
            n += 1
    # CMake's modules (its CMAKE_ROOT), and CMake's and Ninja's licences
    croot = os.path.join(android_toolchain, 'cmake-root')
    for root, dirs, files in os.walk(croot):
        for f in files:
            src = os.path.join(root, f)
            copy_file(src, os.path.join(dest, 'cmake', os.path.relpath(src, croot)))
            n += 1
    lic = os.path.join(dest, 'licenses')
    for f in glob.glob(os.path.join(android_toolchain, 'licenses', '*')):
        copy_file(f, os.path.join(lic, os.path.basename(f)))
    copy_file(os.path.join(ndk, 'NOTICE'), os.path.join(lic, 'android-ndk-NOTICE.txt'))
    copy_file(os.path.join(ndk, 'NOTICE.toolchain'), os.path.join(lic, 'android-ndk-toolchain-NOTICE.txt'))
    return n


def stage_vulkan_headers(src, dest, stamp_parts):
    """The C headers cores/xbox/gpu/nv2a_vk.c includes (vulkan_core.h and what that includes) and
    their licence. Returns the number of files."""
    files = [os.path.join('vulkan', f) for f in ('vulkan_core.h', 'vk_platform.h')]
    files += [os.path.join('vk_video', os.path.basename(f)) for f in sorted(glob.glob(os.path.join(src, 'include', 'vk_video', '*.h')))]
    for rel in files:
        copy_file(os.path.join(src, 'include', rel), os.path.join(dest, 'cores', 'xbox', 'vulkan-headers', rel))
    stamp_parts.append(('vulkan-headers/vulkan_core.h', os.path.join(src, 'include', 'vulkan', 'vulkan_core.h')))
    copy_file(os.path.join(src, 'LICENSES', 'Apache-2.0.txt'), os.path.join(dest, 'licenses', 'Vulkan-Headers-LICENSE.txt'))
    return len(files)


def stage_cores(dest, cores_build, platform='windows', ndk=None, android_toolchain=None, cache=None,
                app='the program'):
    """The Xbox / Xbox 360 part of the kit (see the top; Linux and Android: the Xbox 360's; Windows
    also the MinGW-w64 toolchain, cache: fetch_toolchain.py's folder). Returns the number of files."""
    import build_xbox_code
    windows = platform == 'windows'
    consoles = ('x360',) if platform == 'android' else ('x360', 'xbox')   # (the original Xbox isn't on Android yet)
    n = 0
    stamp_parts = []
    # the cores' own CMake projects as committed (their sources, templates, licences)
    for rel in tracked(*(f'cores/{c}' for c in consoles)):
        if rel.startswith('cores/xbox/toolkit'):
            continue   # (tools/fetch_cores.py's: what they say is in cores/xbox/xboxrecomp/ already)
        stamp_parts.append((rel, os.path.join(REPO, *rel.split('/'))))
        if rel.split('/')[2] in ('patches', 'selftest'):
            continue   # (in the toolkits already; and the checks a player's build leaves out)
        refuse_key_code([rel])
        copy_file(os.path.join(REPO, *rel.split('/')), os.path.join(dest, *rel.split('/')))
        n += 1
    # what they build against that the program's own files hold: the family interface (already
    # in the kit's runtime/), the Xbox recipes (already in recipes/), the pinned compiler
    for rel in tracked('runtime/family/family.h', *(f'recipes/{c}' for c in consoles), 'tools/fetch_toolchain.py',
                       'tools/build_xbox_code.py', 'tools/xbox_code_inputs.py'):
        stamp_parts.append((rel, os.path.join(REPO, *rel.split('/'))))
    if windows:
        # the MinGW-w64 toolchain file the player's build uses (tools/build_xbox_code.py) and what
        # it names: the sysroot, CMake, Ninja, llvm-ar and the builtins (pinned in fetch_toolchain.py,
        # which the stamp holds already)
        rel = 'cmake/llvm-mingw-toolchain.cmake'
        copy_file(os.path.join(REPO, *rel.split('/')), os.path.join(dest, *rel.split('/')))
        stamp_parts.append((rel, os.path.join(REPO, *rel.split('/'))))
        n += 1 + fetch_toolchain.stage_mingw_kit(dest, cache or fetch_toolchain.default_cache(), app)
    # ReXGlue's SDK as the program's build installed it (the same build its DLLs are from)
    sdk = os.path.join(cores_build, 'cores', 'rexglue-install')
    if not os.path.exists(os.path.join(sdk, 'lib', 'cmake', 'rexglue', 'rexglueConfig.cmake')):
        sys.exit(f'stage_build_kit: no ReXGlue SDK in {sdk} (build with -DRECOMP_BUILD_CORES=ON first)')
    sdk_dest = os.path.join(dest, 'cores', 'x360', 'sdk')
    android = platform == 'android'
    native = []
    for root, dirs, files in os.walk(sdk):
        # (logs: ReXGlue's own, from a run of its tool; pkgconfig: names this build's folder, and nothing reads it)
        dirs[:] = [d for d in dirs if d not in ('logs', 'pkgconfig')]
        for f in files:
            if f.endswith('.pdb'):
                continue
            src = os.path.join(root, f)
            rel = os.path.relpath(src, sdk).replace('\\', '/')
            # Android: the programs and shared libraries are in the APK's native library folder
            # (tools/package_android.sh -x); the kit lists them, the app links them into place
            # before a build (tools/android_cores.py)
            if android and (rel == 'bin/rexglue' or (rel.startswith('lib/') and rel.endswith('.so'))):
                if rel.endswith('.so'):
                    native.append(os.path.basename(rel))
                continue
            copy_file(src, os.path.join(sdk_dest, rel))
            n += 1
    if android:
        with open(os.path.join(sdk_dest, 'native-libs.txt'), 'w', encoding='utf-8', newline='\n') as f:
            f.write('\n'.join(sorted(native)) + '\n')
        # what the kit has at the top of cores/x360/ (the app removes these, and only these, before
        # it unpacks a newer kit: the folder also holds a developer's imported libraries; BuildKit.kt)
        tops = sorted(set(os.listdir(os.path.join(dest, 'cores', 'x360'))) | {'kit-files.txt'})
        with open(os.path.join(dest, 'cores', 'x360', 'kit-files.txt'), 'w', encoding='utf-8', newline='\n') as f:
            f.write('\n'.join(tops) + '\n')
        n += stage_android_build_tools(dest, ndk, android_toolchain, stamp_parts)
    # the patched toolkits' sources: xboxrecomp's for the build, both stamps for the kit's stamp
    for key in (('rexglue', 'xboxrecomp') if 'xbox' in consoles else ('rexglue',)):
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
                        'this release was built from; tools/fetch_cores.py there fetches the source, takes out what is\n'
                        'named above as cut or dropped, and patches it, the same way.\n')
            continue
        # the files fetched of it (cores/xbox/toolkit-files.txt; as patched) and the ones the patches
        # and cores/xbox/toolkit/ added, and never what a run of its pipeline left in the folder
        listed = subprocess.run(['git', '-C', d, 'ls-files', '-z', '--cached', '--others', '--exclude-standard'],
                                capture_output=True, check=True).stdout.decode('utf-8').split('\0')
        for rel in [p for p in listed if p] + ['.recomparch-source']:
            if '/output/' in f'/{rel}':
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
    # nxdk's MIT text: the original Xbox core's kernel functions hold nxdk's table of display modes (xk_group5.c)
    if 'xbox' in consoles:
        copy_file(os.path.join(REPO, 'cores', 'xbox', 'kernel', 'NXDK-MIT.txt'),
                  os.path.join(dest, 'licenses', 'nxdk-MIT-LICENSE.txt'))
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
    if 'xbox' not in consoles:
        stamp = build_xbox_code.write_kit_stamp(dest, stamp_parts)
        print(f'{n} Xbox 360 build kit files in {dest}/cores (kit stamp {stamp})')
        return n
    # Vulkan's C headers for the original Xbox's graphics-card renderer (cores/xbox/gpu; cores/xbox/
    # CMakeLists.txt finds them there): those the program itself was built with
    vk = os.path.join(cores_build, '_deps', 'vulkan_headers-src')
    if not os.path.exists(os.path.join(vk, 'include', 'vulkan', 'vulkan_core.h')):
        sys.exit(f'stage_build_kit: no Vulkan headers in {vk} (the program\'s build folder has them)')
    n += stage_vulkan_headers(vk, dest, stamp_parts)
    # capstone for xboxrecomp's pipeline, in the kit's Python's own folder (Windows: its ._pth lists
    # it; Linux: tools/build_xbox_code.py names it)
    cap = find_capstone()
    if not cap or not os.path.exists(os.path.join(cap, '__init__.py')):
        sys.exit('stage_build_kit: no Python here has capstone (pip install capstone, or RECOMP_CAPSTONE_DIR=<its '
                 'folder>), which the Xbox build needs')
    if not glob.glob(os.path.join(cap, 'lib', '*.dll' if windows else '*.so*')):
        sys.exit(f'stage_build_kit: the capstone in {cap} has no library for {platform}')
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


def stage_project_files(dest):
    """The project's own files of the kit (kit_files) into dest, with their list. Returns the list."""
    files = kit_files()
    refuse_key_code(files)
    # a package folder is packaged into again (tools/package.ps1): what an earlier kit had there and
    # this one doesn't goes, or it would be in the package still
    gone = set()
    for rel in (code_stamp.kit_files(dest) or set()) - set(files):
        path = os.path.normpath(os.path.join(dest, *rel.split('/')))
        if path.startswith(os.path.normpath(dest) + os.sep) and os.path.isfile(path):
            os.remove(path)
            gone.add(os.path.dirname(path))
    for folder in sorted(gone, key=len, reverse=True):   # (and the folders that are empty now)
        while len(folder) > len(os.path.normpath(dest)) and os.path.isdir(folder) and not os.listdir(folder):
            os.rmdir(folder)
            folder = os.path.dirname(folder)
    for rel in files:
        copy_file(os.path.join(REPO, *rel.split('/')), os.path.join(dest, *rel.split('/')))
    names = os.path.join(dest, *code_stamp.KIT_OVERRIDES.split('/'))
    os.makedirs(os.path.dirname(names), exist_ok=True)
    with open(names, 'w', encoding='utf-8', newline='\n') as f:
        f.write('\n'.join(code_stamp.scan_overrides(REPO)) + '\n')
    files.append(code_stamp.KIT_OVERRIDES)
    # the kit's own list: staged over an older kit (an update), files it no longer has may
    # stay behind; tools/code_stamp.py and the override scan only count the listed ones
    with open(os.path.join(dest, code_stamp.KIT_LIST), 'w', encoding='utf-8', newline='\n') as f:
        f.write('\n'.join(sorted(files)) + '\n')
    print(f'{len(files)} project files in {dest}')
    return files


def stage_lifter(dest, platform, cache):
    """tools/blood/recomparch-lift, which does the slow part of the lifters (tools/build_lifter.py), and its licences.
    (Not in the kit's list of files: it writes what the scripts write, so it changes no stamp.) Android: the
    program itself goes into the app's native library folder (tools/package_android.sh)."""
    if os.environ.get('RECOMP_WITHOUT_BLOOD') == '1':
        for name in ('recomparch-lift', 'recomparch-lift.exe'):     # (left from an earlier run)
            if os.path.isfile(os.path.join(dest, 'tools', 'blood', name)):
                os.remove(os.path.join(dest, 'tools', 'blood', name))
        print('Warning: without the fast lifter (RECOMP_WITHOUT_BLOOD): the Python ones do all the work', file=sys.stderr)
        return
    if platform != 'android':
        name = os.path.basename(build_lifter.default_out(platform))
        copy_file(build_lifter.build(platform, build_lifter.default_out(platform), cache), os.path.join(dest, 'tools', 'blood', name))
    build_lifter.copy_licences(os.path.join(dest, 'licenses'), cache)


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
    ap.add_argument('--ndk', help='Android with --cores-build: the NDK the app was built with')
    ap.add_argument('--android-toolchain', help='Android with --cores-build: tools/build_android_toolchain.sh\'s output '
                                                '(cmake-root/, licenses/)')
    a = ap.parse_args()
    stage_project_files(a.dest)
    stage_lifter(a.dest, a.platform, a.cache)
    if a.platform == 'android':
        # (the Xbox 360 kit only with -x: tools/package_android.sh)
        if a.cores_build:
            stage_cores(a.dest, os.path.abspath(a.cores_build), a.platform, a.ndk, a.android_toolchain)
        return
    if a.cores_build:
        stage_cores(a.dest, os.path.abspath(a.cores_build), a.platform, cache=a.cache, app=a.app)
    sys.argv = [sys.argv[0], '--dest', a.dest, '--app', a.app, '--platform', a.platform, '--cache', a.cache]
    fetch_toolchain.main()


if __name__ == '__main__':
    main()
