#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The Android app's side of building an Xbox 360 game's library on the phone (batch 12 of the
Xbox cores plan, stage 3), as tools/build_xbox_code.py builds it on a PC: the same CMake project
(cores/x360, RECOMP_CORE_PLAYER_BUILD=ON) against the same ReXGlue SDK, with tools that run on
the phone. tools/build_xbox_code.py uses it when it runs in the app (Android's Python says
sys.platform == 'android'; RECOMP_BUILD_FOR=android does the same on a PC, for tests).

What the phone builds with (tools/package_android.sh -x puts it in the APK):
  - programs, in the app's native library folder (Android runs programs only from there, and only
    files named lib*.so get there; RECOMP_NATIVE_DIR, set by the app): libllvm.so (clang and lld
    in one, tools/build_android_toolchain.sh), libcmake.so and libninja.so (CMake and Ninja built
    for Android by the same script), librexglue_codegen.so (ReXGlue's codegen tool, its Android
    build), and ReXGlue's libraries with libc++_shared.so (the game's library links them);
  - in the kit (assets/kit.zip, unpacked into the app's folder): cmake/ (CMake's modules), ndk/
    (the parts of the Android NDK the build reads, in the NDK's own layout so its CMake toolchain
    file works unchanged: build/cmake/, meta/, source.properties and toolchains/llvm/prebuilt/
    linux-x86_64/ with the sysroot (Bionic's and libc++'s headers, the API 33 link stubs) and
    clang's runtime libraries; the folder name is the NDK's, not this phone's), and cores/x360/
    (the core's CMake project; sdk/ with ReXGlue's headers, CMake package and static libraries).

prepare() links the rest into place before each build: the NDK layout's bin/clang, clang++,
ld.lld ... to libllvm.so (LLVM's driver does what the name it is started as says; the NDK's
flags include -no-canonical-prefixes, so clang finds its headers and lld next to that name, not
next to libllvm.so), the SDK's lib/*.so and bin/rexglue to the native library folder (the copies
that ship in the APK: CMake's package checks they are there, the link uses them), and the
sysroot's libc++_shared.so likewise. The native library folder moves with every app update, so
the links are checked every time. Symbolic links in the app's own folder to a program in its
native library folder can be run (the program is the one Android lets the app run).

  python tools/android_cores.py --check     what prepare() finds (or misses), without a build
"""
import os
import sys

API = 33                       # the app's minimum Android version (tools/package_android.sh)
ABI = 'arm64-v8a'
HOST_TAG = 'linux-x86_64'      # the NDK layout's folder name its toolchain file looks for
PROGRAMS = {'cmake': 'libcmake.so', 'ninja': 'libninja.so', 'rexglue': 'librexglue_codegen.so',
            'llvm': 'libllvm.so'}
# LLVM's tools under the names the NDK's toolchain file and clang ask for (all one program)
LLVM_NAMES = ('clang', 'clang++', 'ld.lld', 'ld', 'lld', 'llvm-ar', 'llvm-ranlib', 'llvm-strip',
              'llvm-nm', 'llvm-objcopy', 'llvm-readelf', 'llvm-objdump')
NATIVE_LIBS = 'native-libs.txt'   # cores/x360/sdk/: ReXGlue's .so files the APK carries


def is_android():
    """Whether this build is the phone's (or a test of it on a PC)."""
    return sys.platform == 'android' or os.environ.get('RECOMP_BUILD_FOR') == 'android'


def native_dir():
    """The app's native library folder (the app sets RECOMP_NATIVE_DIR; older builds of the app
    only RECOMP_LLVM_DRIVER, which is in it)."""
    d = os.environ.get('RECOMP_NATIVE_DIR')
    if d:
        return d
    drv = os.environ.get('RECOMP_LLVM_DRIVER')
    return os.path.dirname(drv) if drv else ''


def program(name):
    """A program of the kit: RECOMP_<NAME> (tests: a PC's own), else the native library folder's."""
    override = os.environ.get('RECOMP_' + name.upper().replace('-', '_'))
    if name == 'llvm':
        override = os.environ.get('RECOMP_LLVM_DRIVER') or override
    return override or os.path.join(native_dir(), PROGRAMS[name])


def ndk_root(root):
    return os.path.join(root, 'ndk')


def toolchain_root(root):
    return os.path.join(ndk_root(root), 'toolchains', 'llvm', 'prebuilt', HOST_TAG)


def cmake_root(root):
    """CMake's modules (the patched CMake reads RECOMP_CMAKE_ROOT: tools/android-toolchain)."""
    return os.path.join(root, 'cmake')


def link(target, path):
    """path -> target as a symbolic link, made again when it points elsewhere."""
    try:
        if os.readlink(path) == target:
            return
        os.remove(path)
    except FileNotFoundError:
        pass
    except OSError:
        if os.path.isdir(path) and not os.path.islink(path):
            raise
        os.remove(path)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    os.symlink(target, path)


def prepare(root):
    """Links everything into place (see the top). Returns a list of what is missing ([] = ready)."""
    missing = []
    for name in PROGRAMS:
        if not os.path.isfile(program(name)):
            missing.append(f'{PROGRAMS[name]} (the app\'s native library folder {native_dir() or "?"})')
    tc = toolchain_root(root)
    if not os.path.isdir(os.path.join(tc, 'sysroot', 'usr', 'include')):
        missing.append('the NDK sysroot (ndk/ in the build kit)')
    if not os.path.isfile(os.path.join(cmake_root(root), 'Modules', 'CMake.cmake')):
        missing.append("CMake's modules (cmake/ in the build kit)")
    sdk = os.path.join(root, 'cores', 'x360', 'sdk')
    listed = os.path.join(sdk, NATIVE_LIBS)
    if not os.path.isfile(listed):
        missing.append('ReXGlue\'s SDK (cores/x360/sdk/ in the build kit)')
    if missing:
        return missing
    drv = program('llvm')
    # (RECOMP_LLD_DRIVER: tests on a PC, whose clang and lld are two programs, not one)
    lld = os.environ.get('RECOMP_LLD_DRIVER') or drv
    for n in LLVM_NAMES:
        link(lld if n in ('ld.lld', 'ld', 'lld') else drv, os.path.join(tc, 'bin', n))
    # (links to files only, never to folders: the app removes the kit's folders before it unpacks
    # a new kit, and a walk through a linked folder would remove what it points at)
    nat = native_dir() or os.path.dirname(drv)
    with open(listed, encoding='utf-8') as f:
        libs = [l.strip() for l in f if l.strip()]
    for lib in libs:
        src = os.path.join(nat, lib)
        if not os.path.isfile(src):
            missing.append(f'{lib} (the app\'s native library folder)')
            continue
        link(src, os.path.join(sdk, 'lib', lib))
    link(program('rexglue'), os.path.join(sdk, 'bin', 'rexglue'))
    cxx = os.path.join(nat, 'libc++_shared.so')
    if os.path.isfile(cxx):
        link(cxx, os.path.join(tc, 'sysroot', 'usr', 'lib', 'aarch64-linux-android', 'libc++_shared.so'))
    else:
        missing.append('libc++_shared.so (the app\'s native library folder)')
    return missing


def toolchain_file(root):
    """The NDK's CMake toolchain file, entered through a two-line file of the kit's own: CMake on a
    phone calls its host Android, not Linux, and the NDK's file then sets no host tag (the
    layout's folder name). It has to be set in a toolchain file, which CMake reads again for each
    of its compiler checks (a -D option doesn't reach those)."""
    path = os.path.join(ndk_root(root), 'build', 'cmake', 'recomparch-phone.toolchain.cmake')
    text = (f'# Written by RecompArch (tools/android_cores.py): the NDK\'s toolchain file on a phone\n'
            f'set(ANDROID_HOST_TAG {HOST_TAG})\n'
            f'include("${{CMAKE_CURRENT_LIST_DIR}}/android.toolchain.cmake")\n')
    try:
        with open(path, encoding='utf-8') as f:
            if f.read() == text:
                return path
    except OSError:
        pass
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'w', encoding='utf-8', newline='\n') as f:
        f.write(text)
    return path


def cmake_args(root):
    """The configure options of a phone build: the NDK's toolchain file in the kit's NDK layout,
    the same ABI, Android version and C++ library as the PC's cross build (cmake/cores.cmake)."""
    fwd = lambda p: p.replace('\\', '/')
    return [f'-DCMAKE_TOOLCHAIN_FILE={fwd(toolchain_file(root))}',
            f'-DANDROID_ABI={ABI}', f'-DANDROID_PLATFORM=android-{API}', '-DANDROID_STL=c++_shared',
            # (CMake's host check on a phone would read Termux's $PREFIX/include/android/
            # api-level.h unless the Android version is given)
            f'-DCMAKE_SYSTEM_VERSION={API}',
            # (the codegen tool by its link in the kit's SDK, which stays where it is when an app
            # update moves the native library folder; a cross build needs it named, cores/x360)
            f'-DRECOMP_REXGLUE_HOST_TOOL={fwd(os.path.join(root, "cores", "x360", "sdk", "bin", "rexglue"))}']


def environment(root, env):
    """The environment CMake, Ninja and the compilers run in."""
    env = dict(env)
    env['RECOMP_CMAKE_ROOT'] = cmake_root(root)
    nat = native_dir()
    if nat:
        # (the programs' own libraries: libc++_shared.so and ReXGlue's for the codegen tool)
        env['LD_LIBRARY_PATH'] = nat + (os.pathsep + env['LD_LIBRARY_PATH'] if env.get('LD_LIBRARY_PATH') else '')
    return env


def jobs(cpus=None):
    """How many compiles at once: one per processor, but no more than memory allows (a compile of
    Free Riders' recompiled C++ took at most 0.75 GB in tests, most of them half of that: 1 GB is
    counted for each; Android ends an app that takes too much, so the build stays under half of
    what is free)."""
    cpus = cpus or os.cpu_count() or 4
    try:
        with open('/proc/meminfo', encoding='ascii') as f:
            info = {l.split(':')[0]: int(l.split()[1]) for l in f if l.split()[1:2] and l.split()[1].isdigit()}
        free_mb = info.get('MemAvailable', 0) // 1024
    except (OSError, ValueError, IndexError):
        free_mb = 0
    if free_mb:
        return max(1, min(cpus, free_mb // 2 // 1024))
    return max(1, min(cpus, 4))


def main():
    if '--help' in sys.argv or '-h' in sys.argv or '--check' not in sys.argv:
        print(__doc__)
        return 0
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    missing = prepare(root)
    for name in PROGRAMS:
        print(f'{name}: {program(name)}')
    print(f'jobs: {jobs()}')
    print('ready' if not missing else 'missing: ' + '; '.join(missing))
    return 0 if not missing else 1


if __name__ == '__main__':
    sys.exit(main())
