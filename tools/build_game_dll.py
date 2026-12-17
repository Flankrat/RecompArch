#!/usr/bin/env python3
"""Compiles a game's recompiled code (generated/<game>/, from tools/build_generated.py) into
the library the program loads (runtime/cpu/game_dll.cpp): <game>.dll on Windows, <game>.so on
Linux and Android (--target android: the Android app's, built on a PC or on the phone). This
is how the game's code is made on the player's PC from their own disc, so the published
program holds none of it; developers use it too.

It needs only clang and lld (shipped with the program; for developers Visual Studio's own
LLVM or any LLVM 17+ works): the code is built freestanding, without the C library or any
Microsoft or system headers, and the library imports nothing. The program hands it its
functions when it loads it (ppc_context.h PPCHostApi).

Incremental: a source is compiled again only when it or a header it uses changed (clang's
dependency files) or the compile flags did. Prints "progress <done> <total>" lines for the
launcher's progress bar, then "built <library> in <s> s".

Usage:
  python tools/build_game_dll.py --game brawl --out <user dir>/game_code/brawl.dll
      [--generated generated/brawl] [--runtime runtime] [--objs <folder>]
      [--llvm <folder with clang and lld>] [--jobs N] [--target windows|linux|android]
      [--call-counts]   (counts calls to every function, for the TAS "calls" command)
      [--fma3]          (x86-64 only, also RECOMP_GAME_DLL_FMA3=1: fused multiply-adds as one FMA3
                         instruction; same results, faster, but the library then needs a CPU
                         with FMA3)
      [--diff-check]    (RECOMP_DIFF=<address>[-<end>][,<count>] runs those functions recompiled
                         and in the interpreter and logs what differs: runtime/cpu/diff_check.cpp)
      [--plan <file.json>]  (compiles nothing: writes which files a build would compile, the stamp
                         it would have and the stamp of the library there now; tools/
                         build_game_code.py --check uses it to tell whether the code changed)

<library>.verified: written by tools/build_game_code.py --check when newer scripts make exactly
the code the library was built from (the library's stamp, then the stamp it stands for). The
program takes such a library as up to date (runtime/cpu/game_dll.cpp GameDll_Verified); a build
that links a new library removes it.
"""
import argparse
import hashlib
import json
import os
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
TARGET = {
    # no __chkstk calls (it lives in the C library): the program's threads have committed stacks
    'windows': ['--target=x86_64-pc-windows-msvc', '-mno-stack-arg-probe'],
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
}
# --fma3 (x86-64 targets only, off by default): the CPU's FMA3 instructions are allowed and
# ppc_context.h makes its fused step (fmadd and the like) the compiler's fused multiply-add
# builtin. -ffp-contract=off keeps every other multiply and add rounded on its own, as without
# FMA3. The results stay the same; the library then runs only on CPUs with FMA3.
FMA3_FLAGS = ['-mfma', '-ffp-contract=off', '-DPPC_GAME_DLL_FMA3']
# linker options of the ELF targets. Android: pages up to 16 KB (devices with 16 KB pages load
# only libraries aligned for them) and both symbol hash tables (its loader wants one of them)
LINK = {
    'linux': [],
    'android': ['-z', 'max-page-size=16384', '--hash-style=both'],
}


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


def find_llvm(given):
    """The folder with clang and lld: --llvm, $RECOMP_LLVM, the copy shipped next to the
    program (tools/llvm/bin), Visual Studio's LLVM, or PATH."""
    cands = [given, os.environ.get('RECOMP_LLVM'), os.path.join(REPO, 'tools', 'llvm', 'bin')]
    if os.name == 'nt':
        vswhere = os.path.expandvars(r'%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe')
        if os.path.exists(vswhere):
            vs = subprocess.run([vswhere, '-latest', '-products', '*', '-property', 'installationPath'],
                                capture_output=True, text=True).stdout.strip()
            if vs:
                cands.append(os.path.join(vs, 'VC', 'Tools', 'Llvm', 'x64', 'bin'))
    clang = shutil.which('clang++') or shutil.which('clang')
    if clang:
        cands.append(os.path.dirname(clang))
    for d in filter(None, cands):
        if any(os.path.exists(os.path.join(d, exe(c))) for c in ('clang++', 'clang')):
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


VERIFIED = '.verified'   # <library>.verified (see the top)


def new_stamp(gen, runtime):
    """The stamp a library built now has (tools/code_stamp.py: the generator's part from
    generated/<game>/stamp.txt, plus the runtime files it is compiled against)."""
    root = os.path.dirname(os.path.abspath(runtime))
    return code_stamp.combine(code_stamp.read_gen(gen), code_stamp.lib_part(root))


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


def write_stamp(gen, runtime, objs):
    """objs/code_stamp.cpp: what this library is made from (new_stamp), which the program
    compares with its own. Rewritten only when it changes, so it doesn't make itself compile
    again."""
    path = os.path.join(objs, 'code_stamp.cpp')
    text = stamp_source(new_stamp(gen, runtime))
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
    ap.add_argument('--out', required=True, help='the library to write (.dll / .so)')
    ap.add_argument('--generated', help='the generated code (default generated/<game>)')
    ap.add_argument('--runtime', default=os.path.join(REPO, 'runtime'), help='the runtime sources (ppc_context.h)')
    ap.add_argument('--objs', help='object files folder (default <out>.objs)')
    ap.add_argument('--llvm', help='folder with clang and lld')
    # (a phone: half its cores, at most 4: the biggest files take a lot of memory to optimise,
    # and a phone that runs short ends the app)
    ap.add_argument('--jobs', type=int, default=max(1, min(4, (os.cpu_count() or 2) // 2)) if sys.platform == 'android'
                    else os.cpu_count() or 4)
    ap.add_argument('--target', choices=sorted(TARGET),
                    default='windows' if os.name == 'nt' else 'android' if sys.platform == 'android' else 'linux')
    ap.add_argument('--call-counts', action='store_true',
                    help='count calls to every main.dol function, for the TAS "calls" command (docs/tas.md)')
    ap.add_argument('--plan', metavar='FILE',
                    help='compile nothing: write to FILE (JSON) which files a build would compile, the stamp it '
                         'would have and the stamp of the library there now')
    ap.add_argument('--diff-check', action='store_true',
                    help='debugging: RECOMP_DIFF=<address>[-<end>][,<count>] runs those functions recompiled and in '
                         'the interpreter from the same start and logs what differs (runtime/cpu/diff_check.cpp)')
    ap.add_argument('--fma3', action='store_true',
                    help='x86-64 targets (windows, linux): compute fused multiply-adds with the FMA3 '
                         'instruction (also turned on by RECOMP_GAME_DLL_FMA3=1). Same results, faster; '
                         'a library built with it needs a CPU with FMA3')
    a = ap.parse_args()
    if a.call_counts and a.diff_check:
        ap.error('--call-counts and --diff-check use the same hook: pick one')
    if a.fma3 and a.target == 'android':
        ap.error('--fma3 is for the x86-64 targets (windows, linux) only')
    # (the environment variable is ignored for the ARM64 target, where FMA3 does not exist)
    fma3 = a.target != 'android' and (a.fma3 or os.environ.get('RECOMP_GAME_DLL_FMA3') == '1')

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
    if fma3:   # (part of the flags signature too)
        flags += FMA3_FLAGS
    # (--plan: the stamp file isn't written, it would make itself look changed)
    stamp_path = os.path.join(objs, 'code_stamp.cpp') if a.plan else write_stamp(gen, a.runtime, objs)
    srcs = sources(gen) + [os.path.join(cpu, 'game_dll_support.cpp'), stamp_path]

    # flags changed (another compiler, another runtime folder): everything again
    sig = hashlib.sha1(('\n'.join([clang] + flags)).encode()).hexdigest()
    sig_file = os.path.join(objs, 'flags.sha1')
    same_flags = os.path.exists(sig_file) and open(sig_file).read() == sig

    def obj_of(src):
        rel = os.path.relpath(src, gen) if src.startswith(gen) else 'runtime_' + os.path.basename(src)
        return os.path.join(objs, rel.replace(os.sep, '_').replace('/', '_') + '.o')

    todo = [s for s in srcs if not same_flags or stale(s, obj_of(s), obj_of(s) + '.d')]
    if a.plan:
        write_plan(a.plan, a.out, gen, objs, srcs, todo, stamp_path, same_flags, new_stamp(gen, a.runtime))
        return

    def compile_one(src):
        obj = obj_of(src)
        # the support file's own memcpy/memset must stay loops, not calls to themselves
        extra = ['-fno-builtin'] if src.endswith('game_dll_support.cpp') else []
        # recompiled DSP microcode (tools/build_generated.py dsp_microcode): the DSP interpreter's
        # handlers built against the freestanding shim (runtime/audio/dsp_lle/aot/dll_shim)
        if os.path.relpath(src, gen).replace(os.sep, '/').startswith('dsp/'):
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
        return src, r.returncode, r.stderr

    total, done, failed = len(todo), 0, []
    print(f'compiling {total} of {len(srcs)} files with {clang}', flush=True)
    print(f'progress 0 {total}', flush=True)
    with ThreadPoolExecutor(a.jobs) as ex:
        for fut in as_completed([ex.submit(compile_one, s) for s in todo]):
            src, rc, err = fut.result()
            done += 1
            if rc:
                failed.append(src)
                sys.stderr.write(f'{src}:\n{err[:3000]}\n')
            print(f'progress {done} {total}', flush=True)
    if failed:
        sys.exit(f'build_game_dll: {len(failed)} files failed to compile')
    with open(sig_file, 'w') as f:
        f.write(sig)

    # link: no C library, no entry point; the only export is RecompGame_Init
    rsp = os.path.join(objs, 'link.rsp')
    with open(rsp, 'w') as f:
        f.write('\n'.join('"' + obj_of(s).replace('\\', '/') + '"' for s in srcs))
    tmp = a.out + '.tmp'
    os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)   # (the linker writes there)
    if a.target == 'windows':
        # (no import library: nothing links against it, the program finds RecompGame_Init itself)
        cmd, linker = tool(llvm, 'lld-link')
        cmd += ['/dll', '/noentry', '/nodefaultlib', '/noimplib', '/out:' + tmp, '@' + rsp]
    else:
        cmd, linker = tool(llvm, 'ld.lld')
        cmd += ['-shared', '-z', 'defs', '-z', 'now', *LINK[a.target], '-o', tmp, '@' + rsp]
    r = subprocess.run(cmd, executable=linker, capture_output=True, text=True)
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
