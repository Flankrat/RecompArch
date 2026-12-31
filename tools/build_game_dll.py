#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Compiles a game's recompiled code (generated/<game>/, from tools/build_generated.py) into
the library the program loads (runtime/cpu/game_dll.cpp): <game>.dll on Windows, <game>.so on
Linux and Android (--target android: the Android app's, built on a PC or on the phone),
<game>.dylib on macOS (Apple silicon). This
is how the game's code is made on the player's PC from their own disc, so the published
program holds none of it; developers use it too.

It needs only clang and lld (shipped with the program; for developers Visual Studio's own
LLVM or any LLVM 17+ works): the code is built freestanding, without the C library or any
Microsoft or system headers, and the library imports nothing. The program hands it its
functions when it loads it (ppc_context.h PPCHostApi).

Incremental: a source is compiled again only when it or a header it uses changed (clang's
dependency files; the runtime's by their content, files_used) or the compile flags did. A build
that was stopped goes on with what it had compiled. Prints "progress <done> <total>" lines for
the launcher's progress bar, then "built <library> in <s> s".

Usage:
  python tools/build_game_dll.py --game brawl --out <user dir>/game_code/brawl.dll
      [--generated generated/brawl] [--runtime runtime] [--objs <folder>]
      [--llvm <folder with clang and lld>] [--jobs N] [--target windows|linux|android|macos]
      [--call-counts]   (counts calls to every function, for the TAS "calls" command)
      [--force-plain]   (also RECOMP_GAME_DLL_PLAIN=1: the plain variant even on a processor
                         with FMA3; see below)
      [--diff-check]    (RECOMP_DIFF=<address>[-<end>][,<count>] runs those functions recompiled
                         and in the interpreter and logs what differs: runtime/cpu/diff_check.cpp)
      [--plan <file.json>]  (compiles nothing: writes which files a build would compile, the stamp
                         it would have and the stamp of the library there now; tools/
                         build_game_code.py --check uses it to tell whether the code changed)

The variant (tools/code_stamp.py VARIANTS; the stamp's "cpu:" part) follows the PC that builds:
an x86-64 library built for this PC's own system on a processor with FMA3 computes fused
multiply-adds with that instruction (fma3: same results, faster); otherwise, and for any other
target, it is plain (arm64 for Android and macOS). The scripts ask the processor through a tiny probe
library compiled once with the same clang into the objects folder (cpu_probe-*.dll / .so) and
loaded here; if that fails the build is plain and says why. The program refuses an fma3
library on a processor without FMA3 before running any of it, and the launcher then builds it
again, plain. The build log's "code variant:" line says which one was built and why.
  --force-plain, RECOMP_GAME_DLL_PLAIN=1   plain whatever the processor: for testing, and for
                         anything that ships game code built here to other PCs
  RECOMP_TEST_NO_FMA3=1  tests only: this processor counts as one without FMA3, here and in
                         the program (runtime/cpu/game_dll.cpp)
The former --fma3 and RECOMP_GAME_DLL_FMA3 are gone: the choice is automatic now.

<library>.verified: written by tools/build_game_code.py --check when newer scripts make exactly
the code the library was built from (the library's stamp, then the stamp it stands for). The
program takes such a library as up to date (runtime/cpu/game_dll.cpp GameDll_Verified); a build
that links a new library removes it.
"""
import argparse
import hashlib
import json
import os
import platform
import re
import shutil
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor, as_completed

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(REPO, 'tools'))
import code_stamp  # noqa: E402  (what the library is made from)

# The flags every source is compiled with. Freestanding: clang's own headers only (stdint.h,
# stddef.h, limits.h); ppc_context.h maps memcpy, fabs and the like to compiler builtins and
# rounding to the program's functions. -fno-strict-aliasing: the code reads the same memory as
# different types (clang-cl and MSVC never assume otherwise either). Unwind tables: the runtime
# leaves guest code with longjmp (OSLoadContext), which on Windows walks every frame with them.
COMMON = ['-ffreestanding', '-nostdlibinc', '-fno-math-errno', '-fno-strict-aliasing',
          '-fasynchronous-unwind-tables', '-fno-stack-protector', '-fno-exceptions', '-fno-rtti',
          '-O2', '-std=c++20', '-DPPC_GAME_DLL', '-w']
MACOS_MIN = '14.0'
TARGET = {
    # stack probes on (the compiler's default): a function whose frame is over a page calls
    # __chkstk first, which the library has itself (runtime/cpu/game_dll_stack_probe.h: no C
    # library here). The stacks are committed only as they grow, a page at a time past a guard
    # page; without the probe a big frame (an unoptimized huge function's) jumped past it and
    # the game ended (Metroid Prime Trilogy entering Metroid Prime 1)
    'windows': ['--target=x86_64-pc-windows-msvc'],
    'linux': ['--target=x86_64-unknown-linux-gnu', '-fPIC', '-fvisibility=hidden'],
    # the Android app (arm64-v8a, Android 13+): the same freestanding library for ARM64. Any
    # clang 17+ can make it (the NDK's, or the build kit's on the phone): nothing from the NDK's
    # sysroot is used
    # -ffp-contract=off: ARM64 clang would otherwise fuse a multiply and an add into one
    # instruction (one rounding instead of two), so results would differ from the console's and
    # from the PC's (x86-64 builds have no FMA here). -fsigned-char: char is signed on x86-64 and
    # on the console's compilers, unsigned on ARM64 by default
    'android': ['--target=aarch64-linux-android33', '-fPIC', '-fvisibility=hidden', '-ffp-contract=off',
                '-fsigned-char'],
    # macOS on Apple silicon: ARM64 with the same two switches as Android, in Apple's format
    # (Mach-O). Nothing of Apple's SDK is used, so a player needs no Xcode and no command line
    # tools. MACOS_MIN is the oldest macOS the library loads on: keep it equal to the program's
    # (CMakeLists.txt CMAKE_OSX_DEPLOYMENT_TARGET)
    'macos': [f'--target=arm64-apple-macos{MACOS_MIN}', '-fPIC', '-fvisibility=hidden', '-ffp-contract=off',
              '-fsigned-char'],
}
# The variant's own compile options (fma3: ppc_context.h's fused step as the compiler's fused
# multiply-add builtin) are in tools/code_stamp.py VARIANTS, next to the stamp part naming it.
# linker options of the ELF targets. Android: pages up to 16 KB (devices with 16 KB pages load
# only libraries aligned for them) and both symbol hash tables (its loader wants one of them)
LINK = {
    'linux': [],
    'android': ['-z', 'max-page-size=16384', '--hash-style=both'],
}


def lib_ext(target):
    """The library's file ending (runtime/cpu/game_dll.cpp GameDll_PathFor has the same)."""
    return {'windows': '.dll', 'macos': '.dylib'}.get(target, '.so')


def host_target():
    """The target of the computer this runs on."""
    if os.name == 'nt':
        return 'windows'
    return {'android': 'android', 'darwin': 'macos'}.get(sys.platform, 'linux')


def link_command(llvm, target, out, inputs):
    """(command, the program to start it with) that links objects (or an @response file; full paths)
    into a library without a C library and with every name in it defined. Without the output option:
    run_linker adds it, in the library's folder. out is the file the linker writes (macOS names the
    library after it)."""
    if target == 'windows':
        # (no import library: nothing links against it, the program finds RecompGame_Init itself)
        cmd, linker = tool(llvm, 'lld-link')
        cmd += ['/dll', '/noentry', '/nodefaultlib', '/noimplib', *inputs]
    elif target == 'macos':
        # Apple silicon runs only signed code; -adhoc_codesign makes lld write a signature without
        # an identity (a checksum of every page), which is all macOS asks of a library made on the
        # Mac that loads it
        cmd, linker = tool(llvm, 'ld64.lld')
        cmd += ['-dylib', '-arch', 'arm64', '-platform_version', 'macos', MACOS_MIN, MACOS_MIN, '-adhoc_codesign',
                '-install_name', '@rpath/' + os.path.basename(out).removesuffix('.tmp'), *inputs]
    else:
        cmd, linker = tool(llvm, 'ld.lld')
        cmd += ['-shared', '-z', 'defs', '-z', 'now', *LINK[target], *inputs]
    return cmd, linker


def exe(name):
    return name + ('.exe' if os.name == 'nt' else '')


def tool(llvm, name):
    """How to run one of LLVM's programs: [program] and the executable to start it with. On
    Android clang and lld are one program (LLVM's multicall driver, RECOMP_LLVM_DRIVER: the app's
    libllvm.so, tools/build_android_toolchain.sh) that does what the name it is started as says,
    so it runs under the tool's name (argv[0]) rather than its own file name."""
    driver = os.environ.get('RECOMP_LLVM_DRIVER')
    if driver:
        return [name], driver
    path = os.path.join(llvm, exe(name))
    return [path], path


def run_linker(cmd, linker, out):
    """Runs lld (cmd without its output option; every other path in it a full one) so that it writes
    the file out: lld-link takes "/out:", the others "-o". It is started IN the file's folder and
    given the file's name alone. lld writes to a new file beside the finished one first and gets its
    name from LLVM's createUniqueFile, which puts a random digit in place of every "%" of the path it
    is given, the folders' too: with "D:/100% games/..." it asked for a file in a folder that isn't
    there, and every build in such a folder ended with "cannot open output file"."""
    folder, name = os.path.split(os.path.abspath(out))
    output = ['/out:' + name] if '/dll' in cmd else ['-o', name]
    return subprocess.run([*cmd, *output], executable=os.path.abspath(linker), cwd=folder, capture_output=True, text=True)


def _llvm_folders(given):
    """find_llvm's folders in its order, each worked out only when the ones before it have no clang: asking
    Visual Studio's installer or loading the downloader takes a good part of what a small compile does."""
    yield given
    yield os.environ.get('RECOMP_LLVM')
    yield os.path.join(REPO, 'tools', 'llvm', 'bin')
    try:
        import fetch_toolchain
        yield os.path.join(fetch_toolchain.developer_dir(fetch_toolchain.default_cache(),
                                                         fetch_toolchain.host_platform()), 'bin')
    except (ImportError, AttributeError):
        pass   # an older kit without it
    if os.name == 'nt':
        vswhere = os.path.expandvars(r'%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe')
        if os.path.exists(vswhere):
            vs = subprocess.run([vswhere, '-latest', '-products', '*', '-property', 'installationPath'],
                                capture_output=True, text=True).stdout.strip()
            if vs:
                yield os.path.join(vs, 'VC', 'Tools', 'Llvm', 'x64', 'bin')
    clang = shutil.which('clang++') or shutil.which('clang')
    if clang:
        yield os.path.dirname(clang)


def find_llvm(given):
    """The folder with clang and lld: --llvm, $RECOMP_LLVM, the copy shipped next to the
    program (tools/llvm/bin), in a source checkout the pinned LLVM's developer copy (the one the
    program itself is built with: tools/fetch_toolchain.py --developer), Visual Studio's LLVM,
    or PATH."""
    for d in _llvm_folders(given):
        if d and any(os.path.exists(os.path.join(d, exe(c))) for c in ('clang++', 'clang')):
            return d
    sys.exit('build_game_dll: clang not found (pass --llvm <folder with clang and lld>)')


def sources(gen):
    """generated/<game>/sources.txt's list, one path per line relative to it (tools/recomp.py
    writes the heaviest first, so the slowest start first)."""
    try:
        with open(os.path.join(gen, 'sources.txt'), encoding='utf-8') as f:
            names = [ln.strip() for ln in f if ln.strip()]
    except OSError:
        names = []
    if not names:
        sys.exit(f'build_game_dll: no sources in {gen}/sources.txt (run tools/build_generated.py)')
    return [os.path.join(gen, *n.split('/')) for n in names]


def slowest_first(srcs, gen):
    """The order to start the compiles in, so that nothing slow begins when the rest is nearly done: the recompiled DSP
    microcode first (a few files, among the slowest of a game: at the end of the list they ran alone for 11 of The
    Thousand-Year Door's 28 seconds), then sources.txt's order, the heaviest first. The linker gets the files in
    sources.txt's order all the same."""
    dsp = os.path.join(gen, 'dsp', 'ucode_')
    return sorted(srcs, key=lambda s: 0 if s.startswith(dsp) else 1)


def deps(depfile):
    """The files a compile used, from clang's Make-style dependency file (None: none yet)."""
    try:
        with open(depfile) as f:
            text = f.read()
    except OSError:
        return None
    text = text.replace('\\\n', ' ')
    text = text[text.find(': ') + 2:]               # after "<object>: " (a drive's ':' has no space)
    return [p.replace('\\ ', ' ') for p in re.split(r'(?<!\\)\s+', text) if p]


def stale(src, obj, depfile):
    """True if obj must be compiled again."""
    if not os.path.exists(obj):
        return True
    used = deps(depfile)
    if not used:
        return True
    t = os.path.getmtime(obj)
    for p in used:
        try:
            if os.path.getmtime(p) > t:
                return True
        except OSError:
            return True                            # a header that went away
    return False


def files_used(depfile, gen, known):
    """One hash over the files outside the generated code that a compile used: the runtime's and clang's own headers. Their
    dates don't tell whether they changed: an update's files can be older than the objects a player's PC made before it
    (unpacked by hand they have the day they were packed, through the hub the minute they were downloaded). The generated
    code and the stamp file beside the objects are written on this PC, only where they changed: their dates do.
    known: {path: hash} of the files read so far."""
    h, written_here = hashlib.sha1(), tuple(os.path.join(os.path.abspath(d), '') for d in (gen, os.path.dirname(depfile)))
    for path in deps(depfile) or ():
        path = os.path.abspath(path)
        if path.startswith(written_here):
            continue
        if path not in known:
            try:
                with open(path, 'rb') as f:
                    known[path] = hashlib.sha1(f.read()).hexdigest()
            except OSError:
                known[path] = 'missing'
        h.update(f'{os.path.basename(path)}\0{known[path]}\0'.encode())
    return h.hexdigest()


USED = '.used'   # <object>.used: files_used when it was compiled


def of_other_files(obj, gen, same_runtime, known):
    """Whether an object was compiled against other files than there are now. One without the note is from before there were
    notes (or its build was stopped just then): same_runtime, whether the stamp its folder was last built for names the
    runtime files of now, decides."""
    try:
        with open(obj + USED, encoding='utf-8') as f:
            return f.read() != files_used(obj + '.d', gen, known)
    except (OSError, ValueError):
        return not same_runtime


def forget(obj):
    """An object and its note go, if they are there (another build of the same game may be faster)."""
    for path in (obj, obj + USED):
        try:
            os.remove(path)
        except FileNotFoundError:
            pass


def note_used(obj, gen, known):
    with open(obj + USED, 'w', encoding='utf-8') as f:
        f.write(files_used(obj + '.d', gen, known))


VERIFIED = '.verified'   # <library>.verified (see the top)

# the switches of the variant choice (see the top)
FORCE_PLAIN_ENV = 'RECOMP_GAME_DLL_PLAIN'
NO_FMA3_ENV = 'RECOMP_TEST_NO_FMA3'     # (runtime/cpu/game_dll.cpp reads it too)
OLD_FMA3_ENV = 'RECOMP_GAME_DLL_FMA3'   # (no longer read; a note says so)


def env_on(name):
    """Whether an on/off environment variable is on ("1", "true", "yes", "on")."""
    return os.environ.get(name, '').strip().lower() in ('1', 'true', 'yes', 'on')


def own_target():
    """The target that is this PC's own when it is an x86-64 one ('windows' or 'linux'), else
    None (an ARM64 PC, Android): only there can the build ask the processor."""
    if platform.machine().lower() not in ('amd64', 'x86_64', 'x64'):
        return None
    if os.name == 'nt':
        return 'windows'
    if sys.platform.startswith('linux') and sys.platform != 'android':
        return 'linux'
    return None


def choose_variant(target, force_plain, ask_cpu):
    """(variant, why) for a library of this target (tools/code_stamp.py VARIANTS). force_plain:
    the reason it is forced plain, or None. ask_cpu() runs the processor rule on this PC:
    (True or False, None) or (None, why it couldn't)."""
    if target in ('android', 'macos'):
        return 'arm64', 'ARM64 target (its fused multiply-add always exists)'
    if force_plain:
        return 'plain', f'forced plain ({force_plain})'
    if target != own_target():
        return 'plain', f'built for {target}, not for this PC'
    if env_on(NO_FMA3_ENV):
        return 'plain', f'this processor lacks FMA3 ({NO_FMA3_ENV} set)'
    has, why = ask_cpu()
    if has is None:
        return 'plain', f'the processor probe failed: {why}'
    return ('fma3', 'this processor has FMA3') if has else ('plain', 'this processor lacks FMA3')


# The probe: runtime/cpu/cpu_fma3.h's rule (the one the program uses before loading a library)
# in a library of its own with one function, compiled like the game's library (freestanding,
# nothing imported) and called through ctypes. Kept in the objects folder under a name made
# from what it is built from, so it is compiled once (well under a second) and then only
# loaded; the answer itself is not kept, so a work folder moved to another PC asks again.
PROBE_SOURCE = '''// written by tools/build_game_dll.py: the processor rule for the scripts
#include "cpu_fma3.h"
#ifdef _WIN32
extern "C" __declspec(dllexport) int RecompProbe_Fma3() { return GameDll_CpuHasFma3() ? 1 : 0; }
#else
extern "C" __attribute__((visibility("default"))) int RecompProbe_Fma3() { return GameDll_CpuHasFma3() ? 1 : 0; }
#endif
'''


def probe_cpu(llvm, target, runtime, objs):
    """Runs the processor rule on this PC: (True/False, None), or (None, why) when the probe
    couldn't be built or run. target must be this PC's own (own_target)."""
    cpu = os.path.join(runtime, 'cpu')
    try:
        with open(os.path.join(cpu, 'cpu_fma3.h'), 'rb') as f:
            rule = f.read()
    except OSError:
        return None, f'{os.path.join(cpu, "cpu_fma3.h")} is missing'
    clang_cmd, clang = tool(llvm, 'clang++')
    if not os.path.exists(clang):
        clang_cmd, clang = tool(llvm, 'clang')
    key = hashlib.sha1('\0'.join([PROBE_SOURCE, rule.decode('utf-8', 'replace'), clang, target]).encode())
    lib = os.path.join(objs, f'cpu_probe-{key.hexdigest()[:12]}' + ('.dll' if target == 'windows' else '.so'))
    if not os.path.exists(lib):
        why = build_probe(clang_cmd, clang, llvm, target, cpu, lib)
        if why:
            return None, why
    try:
        import ctypes
        fn = ctypes.CDLL(os.path.abspath(lib)).RecompProbe_Fma3
        fn.restype = ctypes.c_int
        fn.argtypes = []
        return fn() == 1, None
    except (OSError, AttributeError) as e:
        return None, f'loading {os.path.basename(lib)} failed ({e})'


def build_probe(clang_cmd, clang, llvm, target, cpu, lib):
    """Compiles and links the probe library (probe_cpu) to lib; None, or why it failed."""
    base = f'{lib}.{os.getpid()}'
    src, obj, tmp = base + '.cpp', base + '.o', base + '.tmp'
    with open(src, 'w', encoding='utf-8', newline='\n') as f:
        f.write(PROBE_SOURCE)
    try:
        r = subprocess.run([*clang_cmd, *COMMON, *TARGET[target], '-I' + cpu, '-c', src, '-o', obj],
                           executable=clang, capture_output=True, text=True)
        if r.returncode:
            return f'compiling it failed: {(r.stdout + r.stderr).strip()[:300]}'
        cmd, linker = link_command(llvm, target, tmp, [os.path.abspath(obj)])
        r = run_linker(cmd, linker, tmp)
        if r.returncode:
            return f'linking it failed: {(r.stdout + r.stderr).strip()[:300]}'
        try:
            os.replace(tmp, lib)
        except PermissionError:
            pass   # (another build of this game just put the same probe there and has it loaded)
        return None
    except OSError as e:
        return f'running {e.filename or "clang"} failed ({e.strerror})'
    finally:
        for p in (src, obj, tmp):
            if os.path.exists(p):
                os.remove(p)


def new_stamp(gen, runtime, variant):
    """The stamp a library built now has (tools/code_stamp.py: the generator's part from
    generated/<game>/stamp.txt, the runtime files it is compiled against and its variant)."""
    root = os.path.dirname(os.path.abspath(runtime))
    return code_stamp.with_variant(code_stamp.combine(code_stamp.read_gen(gen), code_stamp.lib_part(root)), variant)


def stamp_source(stamp):
    return f'extern "C" const char g_ppcCodeStamp[] = "{stamp}";\n'


def built_stamp(objs):
    """The stamp the last build compiled in (objs/code_stamp.cpp), or None."""
    try:
        with open(os.path.join(objs, 'code_stamp.cpp'), encoding='utf-8') as f:
            m = re.search(r'g_ppcCodeStamp\[\] = "([^"]*)"', f.read())   # (not extern "C")
        return m.group(1) if m else None
    except OSError:
        return None


def file_has(path, text):
    """Whether a file (a library: its stamp is a string in it) holds text."""
    try:
        with open(path, 'rb') as f:
            return text.encode() in f.read()
    except OSError:
        return False


def write_stamp(gen, runtime, objs, variant):
    """objs/code_stamp.cpp: what this library is made from (new_stamp), which the program
    compares with its own. Rewritten only when it changes, so it doesn't make itself compile
    again."""
    path = os.path.join(objs, 'code_stamp.cpp')
    text = stamp_source(new_stamp(gen, runtime, variant))
    try:
        with open(path, encoding='utf-8') as f:
            if f.read() == text:
                return path
    except OSError:
        pass
    with open(path, 'w', encoding='utf-8') as f:
        f.write(text)
    return path



def compiler_crashed(returncode, stderr):
    """Whether a compile failed because the compiler itself crashed, rather than because of an
    error in the code: clang's crash banner, or the exit codes a crash gives (a signal on Linux:
    negative; an exception on Windows, e.g. 0xC0000005 access violation, 0xC00000FD stack
    overflow). An ordinary compile error exits 1."""
    if returncode == 0:
        return False
    if 'PLEASE submit a bug report' in (stderr or ''):
        return True
    return returncode < 0 or (returncode & 0xFFFFFFFF) >= 0xC0000000

def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--game', required=True, help='recipe name, e.g. brawl')
    ap.add_argument('--out', required=True, help='the library to write (.dll / .so / .dylib)')
    ap.add_argument('--generated', help='the generated code (default generated/<game>)')
    ap.add_argument('--runtime', default=os.path.join(REPO, 'runtime'), help='the runtime sources (ppc_context.h)')
    ap.add_argument('--objs', help='object files folder (default <out>.objs)')
    ap.add_argument('--llvm', help='folder with clang and lld')
    # (a phone: half its cores, at most 4: the biggest files take a lot of memory to optimise,
    # and a phone that runs short ends the app)
    ap.add_argument('--jobs', type=int, default=max(1, min(4, (os.cpu_count() or 2) // 2)) if sys.platform == 'android'
                    else os.cpu_count() or 4)
    ap.add_argument('--target', choices=sorted(TARGET), default=host_target())
    ap.add_argument('--call-counts', action='store_true',
                    help='count calls to every main.dol function, for the TAS "calls" command (docs/tas.md)')
    ap.add_argument('--plan', metavar='FILE',
                    help='compile nothing: write to FILE (JSON) which files a build would compile, the stamp it '
                         'would have and the stamp of the library there now')
    ap.add_argument('--diff-check', action='store_true',
                    help='debugging: RECOMP_DIFF=<address>[-<end>][,<count>] runs those functions recompiled and in '
                         'the interpreter from the same start and logs what differs (runtime/cpu/diff_check.cpp)')
    ap.add_argument('--force-plain', action='store_true',
                    help=f'build the plain variant even on a processor with FMA3 (also {FORCE_PLAIN_ENV}=1): for '
                         'testing, and for game code that goes to other PCs. Otherwise the variant follows this '
                         f'PC\'s processor ({NO_FMA3_ENV}=1, for tests only, makes it count as one without FMA3)')
    # (the former --fma3: refused before anything else, whatever else is missing)
    if '--fma3' in sys.argv[1:]:
        ap.error('--fma3 is gone: a build now uses FMA3 by itself when this PC\'s processor has it '
                 '(--force-plain builds without)')
    a = ap.parse_args()
    if a.call_counts and a.diff_check:
        ap.error('--call-counts and --diff-check use the same hook: pick one')
    if os.environ.get(OLD_FMA3_ENV):
        print(f'note: {OLD_FMA3_ENV} is no longer read (the variant follows the processor; --force-plain '
              'or RECOMP_GAME_DLL_PLAIN=1 builds plain)', flush=True)

    t0 = time.time()
    # the generated code: --generated, else <work>/generated/<game> (RECOMP_WORK: a hub game's
    # own build folder, tools/build_game_code.py --work; else the checkout or kit)
    gen = a.generated or os.path.join(os.environ.get('RECOMP_WORK') or REPO, 'generated', a.game)
    objs = a.objs or a.out + '.objs'
    os.makedirs(objs, exist_ok=True)
    llvm = '' if os.environ.get('RECOMP_LLVM_DRIVER') else find_llvm(a.llvm)
    clang_cmd, clang = tool(llvm, 'clang++')
    if not os.path.exists(clang):
        clang_cmd, clang = tool(llvm, 'clang')
    cpu = os.path.join(a.runtime, 'cpu')
    flags = COMMON + TARGET[a.target] + ['-I' + cpu, '-I' + a.runtime, '-I' + gen]
    # clang's own headers (stdint.h ...), where clang wouldn't find them from its own path (the
    # Android app: its program is in the app's library folder, its headers in the app's files)
    if os.environ.get('RECOMP_CLANG_RESOURCE_DIR'):
        flags += ['-resource-dir', os.environ['RECOMP_CLANG_RESOURCE_DIR']]
    if a.call_counts:   # (part of the flags signature: switching it compiles everything again)
        flags.append('-DRECOMP_CALL_COUNTS')
    if a.diff_check:
        flags.append('-DRECOMP_DIFF_CHECK')
    # the variant: every object of the library gets its options, and they are part of the flags
    # signature, so a library of the other variant is compiled again whole
    forced = ('--force-plain' if a.force_plain else f'{FORCE_PLAIN_ENV}=1' if env_on(FORCE_PLAIN_ENV) else None)
    variant, why = choose_variant(a.target, forced, lambda: probe_cpu(llvm, a.target, a.runtime, objs))
    print(f'code variant: {variant} ({why})', flush=True)
    flags += code_stamp.VARIANTS[variant]
    stamp_path = os.path.join(objs, 'code_stamp.cpp')
    srcs = sources(gen) + [os.path.join(cpu, 'game_dll_support.cpp'), stamp_path]

    # flags changed (another compiler, another runtime folder): everything again
    sig = hashlib.sha1(('\n'.join([clang] + flags)).encode()).hexdigest()
    sig_file = os.path.join(objs, 'flags.sha1')
    same_flags = os.path.exists(sig_file) and open(sig_file).read() == sig

    # objects made from other files than there are now go before anything is noted about this build, so a
    # build that is stopped finds what it had compiled itself, and nothing older
    known = {}
    lib = f' lib:{code_stamp.lib_part(os.path.dirname(os.path.abspath(a.runtime)))} '
    same_runtime = lib in (built_stamp(objs) or '') + ' '
    outdated = {o for o in (os.path.join(objs, n) for n in os.listdir(objs) if n.endswith('.o'))
                if not same_flags or of_other_files(o, gen, same_runtime, known)}
    if not a.plan:   # (which changes nothing; the stamp file would make itself look changed)
        for o in outdated:
            forget(o)
        for o in (os.path.join(objs, n) for n in os.listdir(objs) if n.endswith('.o')):
            if not os.path.exists(o + USED):
                note_used(o, gen, known)
        with open(sig_file, 'w') as f:
            f.write(sig)
        write_stamp(gen, a.runtime, objs, variant)

    def obj_of(src):
        rel = os.path.relpath(src, gen) if src.startswith(gen) else 'runtime_' + os.path.basename(src)
        return os.path.join(objs, rel.replace(os.sep, '_').replace('/', '_') + '.o')

    todo = [s for s in srcs if obj_of(s) in outdated or stale(s, obj_of(s), obj_of(s) + '.d')]
    if a.plan:
        write_plan(a.plan, a.out, gen, objs, srcs, todo, stamp_path, same_flags, new_stamp(gen, a.runtime, variant))
        return

    def compile_one(src):
        obj = obj_of(src)
        # (an old object must not stand beside a new list of the files used, when this is stopped in between)
        forget(obj)
        # the support file's own memcpy/memset must stay loops, not calls to themselves
        extra = ['-fno-builtin'] if src.endswith('game_dll_support.cpp') else []
        # recompiled DSP microcode (tools/build_generated.py dsp_microcode): the DSP interpreter's
        # handlers built against the freestanding shim (runtime/audio/dsp_lle/aot/dll_shim)
        # (only a file inside the generated folder has a path relative to it: a runtime source on
        # another drive has none, os.path.relpath raises ValueError for it)
        if src.startswith(gen) and os.path.relpath(src, gen).replace(os.sep, '/').startswith('dsp/'):
            lle = os.path.join(a.runtime, 'audio', 'dsp_lle')
            extra = ['-I' + os.path.join(lle, 'aot', 'dll_shim'), '-I' + lle]
        # A compiler that crashed (not an error in the code) is tried again, up to twice: on Dec 8
        # 2026 clang 22 died with an access violation in one of The Wind Waker's files during a
        # busy all-games build, and the same file compiled fine on its own afterwards
        for attempt in range(3):
            r = subprocess.run([*clang_cmd, *flags, *extra, '-MD', '-MF', obj + '.d', '-c', src, '-o', obj],
                               executable=clang, capture_output=True, text=True)
            if not compiler_crashed(r.returncode, r.stderr) or attempt == 2:
                break
            print(f'{os.path.basename(src)}: the compiler crashed (exit {r.returncode:#x}); trying again', flush=True)
        if r.returncode == 0:
            note_used(obj, gen, known)
        return src, r.returncode, r.stderr

    total, done, failed = len(todo), 0, []
    print(f'compiling {total} of {len(srcs)} files with {clang}', flush=True)
    print(f'progress 0 {total}', flush=True)
    with ThreadPoolExecutor(a.jobs) as ex:
        for fut in as_completed([ex.submit(compile_one, s) for s in slowest_first(todo, gen)]):
            src, rc, err = fut.result()
            done += 1
            if rc:
                failed.append(src)
                sys.stderr.write(f'{src}:\n{err[:3000]}\n')
            print(f'progress {done} {total}', flush=True)
    if failed:
        sys.exit(f'build_game_dll: {len(failed)} files failed to compile')

    # link: no C library, no entry point; the only export is RecompGame_Init
    rsp = os.path.join(objs, 'link.rsp')
    with open(rsp, 'w') as f:
        # (full paths: the linker runs in the library's folder, run_linker)
        f.write('\n'.join('"' + os.path.abspath(obj_of(s)).replace('\\', '/') + '"' for s in srcs))
    tmp = a.out + '.tmp'
    os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)   # (the linker writes there)
    cmd, linker = link_command(llvm, a.target, tmp, ['@' + os.path.abspath(rsp)])
    r = run_linker(cmd, linker, tmp)
    if r.returncode:
        sys.exit(f'build_game_dll: link failed:\n{(r.stdout + r.stderr)[:4000]}')
    install(tmp, a.out)
    # (a note that the old library stands for newer sources is about that library only)
    if os.path.exists(a.out + VERIFIED):
        os.remove(a.out + VERIFIED)
    # the game's own icon (tools/game_icon.py made it from the installed disc, in
    # generated/<game>/icon/) next to the library as <game>.ico/.png: the program's windows
    # show it (runtime GameDll_IconPath); the program itself holds no picture from the game
    for ext in ('ico', 'png'):
        icon = os.path.join(gen, 'icon', 'icon.' + ext)
        if os.path.exists(icon):
            shutil.copyfile(icon, os.path.splitext(a.out)[0] + '.' + ext)
    print(f'built {a.out} in {time.time() - t0:.0f} s', flush=True)


def write_plan(path, out, gen, objs, srcs, todo, stamp_path, same_flags, stamp):
    """--plan: what a build would do, as JSON:
      compile          the sources it would compile, besides the stamp file (relative to the
                       generated code; the runtime's support file by its name)
      files            how many sources the library has, besides the stamp file
      flags_changed    the compile flags differ from the last build's (everything compiles)
      stamp            the stamp the library would have
      library_stamp    the stamp of the library there now, if it holds the one its last build
                       compiled in (objs/code_stamp.cpp); else null
    Nothing to compile and a library_stamp: the library is what a build would make, apart
    from its stamp."""
    others = [s for s in srcs if s != stamp_path]
    old = built_stamp(objs)
    plan = {
        'compile': [os.path.relpath(s, gen).replace(os.sep, '/') if s.startswith(gen) else os.path.basename(s)
                    for s in todo if s != stamp_path],
        'files': len(others),
        'flags_changed': not same_flags,
        'stamp': stamp,
        'library_stamp': old if old and file_has(out, old) else None,
    }
    with open(path, 'w', encoding='utf-8') as f:
        json.dump(plan, f, indent=1)
    print(f'plan: {len(plan["compile"])} of {plan["files"]} files would be compiled', flush=True)


def install(new, out):
    """Puts the new library in place: a finished one or the old one, never half. A library
    the program has loaded can't be overwritten on Windows, but it can be renamed: then the
    old one moves aside (<out>.old-<time>) and is removed by a later build once the program
    has let go of it (it restarts after building)."""
    for old in [f for f in os.listdir(os.path.dirname(os.path.abspath(out)))
                if f.startswith(os.path.basename(out) + '.old-')]:
        try:
            os.remove(os.path.join(os.path.dirname(os.path.abspath(out)), old))
        except OSError:
            pass                                # still loaded somewhere: next time
    try:
        os.replace(new, out)
    except PermissionError:
        os.replace(out, f'{out}.old-{int(time.time())}')
        os.replace(new, out)


if __name__ == '__main__':
    main()
