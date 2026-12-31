#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Builds the code of a small console's game on the player's PC (Game Boy, NES, Genesis...; one game file:
runtime/install/rom_games.h), as tools/build_game_code.py does for a disc: the launcher runs it
(runtime/cpu/game_build.cpp) with the Python and clang shipped next to the program.

  1. the console's recompiler (CORES below) turns the game file into C, with the code that earlier
     sessions found missing (--missed)
  2. clang compiles it into one library without any C library (--out), only the files that changed;
     after an update of the program all of them (keep_only)

  python tools/build_rom_code.py --core core_gb --rom <install>/rom.bin --out <library>
      [--missed games/<Name>/missed_code.txt] [--work games/<Name>/build]
      [--progress <file>] [--status <file>] [--jobs N] [--llvm <folder>]
  python tools/build_rom_code.py --stamps-cpp <file>   the program's table of stamps (CMake runs it)

--progress and --status are build_game_code.py's.

Every library holds a stamp, "rom:<core>:<hash>": the hash of the files its console's code is made
with (CORES' files). The program was built with the same table, so it can tell a library an older
version built (runtime/cpu/rom_build.cpp). It is kept apart from tools/code_stamp.py on purpose: a
change here must not make every GameCube and Wii library look outdated.
"""
import argparse
import hashlib
import importlib.util
import os
import re
import subprocess
import sys
import time
from collections import namedtuple
from concurrent.futures import ThreadPoolExecutor, as_completed

TOOLS = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(TOOLS)
sys.path.insert(0, TOOLS)
from gameboy import gba_build  # noqa: E402


def game_boy(rom, out_dir, missed):
    sys.path.insert(0, os.path.join(TOOLS, 'gameboy'))
    import gb_recomp
    files, prog, funcs = gb_recomp.recompile(rom, 'game', out_dir, gb_recomp.read_missed(missed) if missed else ((), ()))
    print(f'{len(prog.code)} instructions in {len(funcs)} functions, {prog.banks} banks; {len(files)} files', flush=True)
    return files


def nes(rom, out_dir, missed):
    from nes import nes_file, recompile
    try:
        files, found = recompile.library(rom, 'game', out_dir, missed)
    except nes_file.BadFile as e:
        raise OSError(str(e))
    print(found, flush=True)
    return files


def snes(rom, out_dir, missed):
    from snes import library
    try:
        files, found = library.library(rom, 'game', out_dir, missed)
    except ValueError as e:
        raise OSError(str(e))
    print(found, flush=True)
    return files


def genesis(rom, out_dir, missed):
    sys.path.insert(0, os.path.join(TOOLS, 'genesis'))
    import md_recomp
    files, found = md_recomp.recompile(rom, 'game', out_dir, md_recomp.read_missed(missed) if missed else ((), ()))
    print(found, flush=True)
    return files


def virtual_boy(rom, out_dir, missed):
    from vb import recompile
    try:
        files, found = recompile.library(rom, 'game', out_dir, missed)
    except ValueError as e:
        raise OSError(str(e))
    print(found, flush=True)
    return files


def playstation(rom, out_dir, missed):
    # (code that is never found is interpreted; a list of what was missed is not kept yet)
    from mips import emit, flow, isa
    from ps1 import exe
    try:
        game = exe.PsxExe.read(rom)
    except exe.ExeError as e:
        raise OSError(str(e)) from e
    prog = flow.Program(isa.R3000A, [flow.Piece(game.base, game.data)], [game.entry]).find()
    files = []
    for name, text in emit.write(prog, 'main', bus='ps1_bus.h').items():
        path = os.path.join(out_dir, name)
        write_if_changed(path, text)
        if name.endswith('.c'):
            files.append(path)
    print(f'{len(prog.functions)} functions; {len(files)} files', flush=True)
    return files


def nintendo_ds(rom, out_dir, missed):
    # (code that is never found is interpreted, as on the PlayStation; no list of what was missed yet)
    import nds_recomp
    import nds_rom
    try:
        game = nds_rom.NdsRom(rom)
        report = nds_recomp.recompile(game, out_dir)
    except nds_rom.NdsError as e:
        raise OSError(str(e)) from e
    print(f'{report.functions} functions, {report.instructions} instructions ({report.hard} left to the interpreter); '
          f'{len(report.files)} files', flush=True)
    return [os.path.join(out_dir, name) for name in report.files]


# (A console whose family is a library beside the program, runtime/install/library_consoles.h, has its entry in a file of its own,
# tools/library_cores/core_<console>.py, which defines CORE. All of them are added below.)
#
# A console: how its game file becomes C (function(rom bytes, folder, missed list or None) -> the
# files), what its library exports and which function of the generated code that is (its header:
# where both are declared), and every file the result depends on (the build kit holds them:
# tools/stage_build_kit.py). Besides:
#   'flags'  more flags for the compiler
#   'targets', 'target_flags'  the systems it can be built for, and flags for one of them
#   'cxx'    True: all of it is C++, the file with what the library exports too (CXX_FLAGS)
#   'std'    'gnu++20': only the console's files that end with .cpp are C++, of that kind. There is no C++ library (the console's own
#            kit folder, in 'flags', has stand-ins for the headers it includes), no exceptions, no code that runs at load
#   'build'  function(Job) instead of 'recompile': builds the library its own way; None, or a sentence that says what is wrong.
#            The library must hold Job.stamp in a string it exports as recomp_rom_stamp. Its objects lie in one of OBJECTS in
#            Job.work, not in folders below: there keep_only removes another version's
CORES = {
    'core_gb': {
        'recompile': game_boy,
        'header': 'gameboy/gbr_abi.h',
        'export': 'const GbrGame* recomp_gb_game(void) { return gbr_game(); }',
        'declare': 'const GbrGame* gbr_game(void);',
        'files': ('tools/gameboy/gb_recomp.py', 'tools/gameboy/sm83.py', 'runtime/gameboy/gbr_abi.h',
                  'runtime/retro/retro_abi.h'),
    },
    'core_gba': gba_build.CORE,
    'core_nes': {
        'recompile': nes,
        'header': 'retro_mesen/nes_game.h',
        'export': 'const NesGame* recomp_nes_game(uint32_t abi) { return nes_game(abi); }',
        'declare': 'const NesGame* nes_game(uint32_t abi);',
        'files': ('tools/cpu8/blocks.py', *(f'tools/m6502/{n}.py' for n in ('isa', 'flow', 'semantics', 'emit_blocks')),
                  *(f'tools/nes/{n}.py' for n in ('nes_file', 'cartridge', 'recompile')),
                  *(f'runtime/m6502/m6502_{n}.h' for n in ('state', 'ops', 'blocks')),
                  *(f'runtime/retro_mesen/nes_{n}.h' for n in ('code', 'game', 'library'))),
    },
    'core_snes': {
        'recompile': snes,
        'header': 'retro_mesen/snes_game.h',
        'export': 'const SnesGame* recomp_snes_game(uint32_t abi, const SnesCodeBus* bus) { return snes_game(abi, bus); }',
        'declare': 'const SnesGame* snes_game(uint32_t abi, const SnesCodeBus* bus);',
        'files': (*(f'tools/cpu8/{n}.py' for n in ('blocks', 'text')), *(f'tools/w65816/{n}.py' for n in ('isa', 'flow', 'semantics', 'emit_blocks')),
                  *(f'tools/spc700/{n}.py' for n in ('isa', 'flow', 'semantics', 'emit_blocks')),
                  *(f'tools/snes/{n}.py' for n in ('cartridge', 'recompile', 'library')),
                  *(f'runtime/w65816/w65816_{n}.h' for n in ('state', 'ops', 'blocks')),
                  *(f'runtime/retro_mesen/snes_{n}.h' for n in ('game', 'library'))),
    },
    'core_md': {
        'recompile': genesis,
        'header': 'retro_sega/sega_game.h',
        'export': 'const SegaGame* recomp_sega_game(uint32_t abi, const SegaHost* host) { return md_game(abi, host); }',
        'declare': 'const SegaGame* md_game(uint32_t abi, const SegaHost* host);',
        'files': ('tools/genesis/md_recomp.py', 'tools/cpu8/blocks.py',
                  *(f'tools/{cpu}/{name}.py' for cpu in ('m68k', 'z80') for name in ('isa', 'flow', 'semantics', 'emit_blocks')),
                  *(f'runtime/{cpu}/{cpu}_{name}.h' for cpu in ('m68k', 'z80') for name in ('state', 'ops', 'blocks')),
                  *(f'runtime/retro_sega/sega_{name}.h' for name in ('cpu', 'game', 'library', 'm68k_bus', 'z80_bus'))),
    },
    'core_vb': {
        'recompile': virtual_boy,
        'header': 'retro_vb/vb_game.h',
        'export': 'const VbGame* recomp_vb_game(uint32_t abi) { return vb_game(abi); }',
        'declare': 'const VbGame* vb_game(uint32_t abi);',
        'files': ('tools/vb/recompile.py', *(f'tools/v810/{n}.py' for n in ('isa', 'flow', 'semantics', 'emit_blocks')),
                  *(f'runtime/v810/v810_{n}.h' for n in ('state', 'ops', 'blocks')),
                  *(f'runtime/retro_vb/vb_{n}.h' for n in ('bus', 'game', 'library'))),
    },
    'core_ps1': {
        'recompile': playstation,
        'header': 'ps1/ps1_play.h',
        'export': 'const Ps1Library* recomp_ps1_game(uint32_t abi) { (void)abi; return &library; }',
        'declare': 'extern const struct MipsPiece mips_piece_main;\nstatic const struct MipsPiece* const pieces[] = { &mips_piece_main };\n'
                   'static const Ps1Library library = { PS1_LIBRARY_ABI, 1, pieces };',
        'flags': ('-DPS1_GAME_LIBRARY', '-I' + os.path.join(ROOT, 'runtime', 'mips')),
        'files': ('tools/ps1/exe.py', 'tools/ps1/__init__.py', 'tools/mips/__init__.py', 'tools/mips/emit.py', 'tools/mips/flow.py', 'tools/mips/isa.py',
                  'tools/mips/semantics.py', 'tools/blood_run.py', 'tools/blood_mips.py', 'runtime/ps1/ps1_play.h', 'runtime/ps1/ps1_bus.h', 'runtime/mips/mips_state.h', 'runtime/mips/mips_ops.h',
                  'runtime/mips/r3000a_cop0.h'),
    },
    # C++ without any C++ library: melonDS's objects through runtime/nds/library/nds_view.h, which exists for the
    # targets below only (runtime/nds/nds_game_library.h). The entry file exports recomp_nds_game itself.
    'core_nds': {
        'recompile': nintendo_ds,
        'cxx': True,
        'header': 'nds/library/nds_game_entry.cpp',
        'export': '',
        'declare': '',
        'flags': ('-DNDS_GAME_LIBRARY',),
        'targets': ('windows', 'linux'),
        # (the ARM9's long functions can need more than a page of stack: no probe, which would be a C library call)
        'target_flags': {'windows': ('-mno-stack-arg-probe',)},
        'files': ('tools/nds_recomp.py', 'tools/nds_rom.py', 'tools/blood_nds.py', 'tools/blood_arm.py', 'tools/blood_run.py', 'tools/arm/emit_blocks.py', 'tools/arm/emit_functions.py',
                  'tools/arm/flow.py', 'tools/arm/isa.py', 'tools/arm/neon.py', 'tools/arm/semantics.py', 'tools/arm/text.py',
                  'tools/arm/thumb2.py', 'tools/arm/unwind.py', 'tools/arm/v5te.py', 'tools/arm/v6k.py', 'tools/arm/v7a.py',
                  'runtime/nds/nds_code.h', 'runtime/nds/library/nds_game_entry.cpp', 'runtime/nds/library/nds_game_abi.h',
                  'runtime/nds/library/nds_view.h', 'runtime/nds/library/nds_view_windows.h', 'runtime/nds/library/nds_view_linux.h',
                  'runtime/arm/arm_ops.h', 'runtime/arm/arm_v5te.h'),
    },
}
OWN = 'tools/build_rom_code.py'
LIBRARY_CORES = 'tools/library_cores'
OBJECTS = ('objs', 'objects')
# What an entry's own 'build' gets: the game file, the library to write, a folder of its own that is kept, the list of missed code
# or None, the folder with clang and lld, 'windows' or 'linux', how many compiles at once, progress(step 1 or 2, done, total, text)
Job = namedtuple('Job', 'rom out work missed llvm target jobs progress stamp')


def library_cores(folder=os.path.join(ROOT, *LIBRARY_CORES.split('/')), broken=None):
    """{core: entry} of the files core_<console>.py in tools/library_cores. broken: a dict that gets {core: why} of those
    that can't be used, which are left out then; without it, the first one's error is raised"""
    found = {}
    for name in sorted(os.listdir(folder)) if os.path.isdir(folder) else ():
        if re.fullmatch(r'core_[a-z0-9]+\.py', name):
            try:
                spec = importlib.util.spec_from_file_location('library_' + name[:-3], os.path.join(folder, name))
                module = importlib.util.module_from_spec(spec)
                spec.loader.exec_module(module)
                found[name[:-3]] = {**module.CORE, 'files': (f'{LIBRARY_CORES}/{name}', *module.CORE['files'])}
            except (Exception, SystemExit) as e:   # (whatever is wrong with one console's file: the others don't need it)
                if broken is None:
                    raise
                broken[name[:-3]] = f'{name}: {type(e).__name__}: {e}'
    return found


# A console whose file can't be used stops only itself on a player's PC. In a checkout it stops the program's build and the
# packaging (all_there), so that it never gets that far.
BROKEN = {}
CORES.update(library_cores(broken=BROKEN))
FLAGS = ['-std=gnu11', '-O2', '-ffreestanding', '-nostdlibinc', '-fno-strict-aliasing', '-fno-stack-protector',
         '-fno-asynchronous-unwind-tables', '-w']
# (C++ cores: no exceptions or run-time types, which would need the C++ library; no multiply-add fusing, so
# that compiled code gives the interpreter's bits)
CXX_FLAGS = ['-std=c++20', '-O2', '-ffreestanding', '-nostdlibinc', '-fno-exceptions', '-fno-rtti', '-fno-strict-aliasing',
             '-ffp-contract=off', '-fno-stack-protector', '-fno-asynchronous-unwind-tables', '-w']


def all_there():
    if BROKEN:
        raise RuntimeError("consoles that can't be used: " + '; '.join(BROKEN.values()))


def unusable(core):
    """Why this console's games can't be built with the files that are here, or None"""
    if core in CORES:
        why = ', '.join(rel for rel in CORES[core]['files'] if not os.path.exists(os.path.join(ROOT, *rel.split('/'))))
        why = why and why + ' is missing'
    else:
        why = BROKEN.get(core, f'{LIBRARY_CORES}/{core}.py is missing')
    return cannot_build(why) if why else None


def cannot_build(why):
    return f"the part of RecompArch that builds this console's games can't be used. Install RecompArch again. ({why})"


def stamp(core, root=ROOT):
    """What a library of this console built from these sources holds"""
    h = hashlib.sha1()
    for rel in (OWN, *CORES[core]['files']):
        with open(os.path.join(root, *rel.split('/')), 'rb') as f:
            h.update(rel.encode() + b'\0' + f.read().replace(b'\r\n', b'\n') + b'\0')
    return f'rom:{core}:{h.hexdigest()[:16]}'


def kit_files():
    """The files a build kit needs for these consoles"""
    all_there()
    return sorted({OWN, *(rel for c in CORES.values() for rel in c['files'])})


def unlisted_headers(core, depfiles):
    """The runtime's headers a library was compiled with (clang's dependency files) that CORES doesn't
    name for its console. In a checkout they are there; the build kit has only the named ones, and a
    change in another one would not make a library outdated."""
    import build_game_dll as dll
    top, used = os.path.join(ROOT, 'runtime'), set()
    for d in depfiles:
        for p in dll.deps(d) or ():
            p = os.path.abspath(p)
            if os.path.normcase(p).startswith(os.path.normcase(top) + os.sep):
                used.add('runtime/' + os.path.relpath(p, top).replace(os.sep, '/'))
    return sorted(used - set(CORES[core]['files']))


def write_if_changed(path, text):
    try:
        with open(path, encoding='utf-8') as f:
            if f.read() == text:
                return
    except OSError:
        pass
    with open(path, 'w', encoding='utf-8', newline='\n') as f:
        f.write(text)


def stamps_cpp():
    all_there()
    rows = ''.join(f'    {{ "{c}", "{stamp(c)}" }},\n' for c in sorted(CORES))
    return ('// Generated by tools/build_rom_code.py: the stamp a small console\'s game library built from\n'
            '// the same sources as this program has (runtime/cpu/rom_build.cpp).\n'
            'struct RomStamp { const char* core; const char* stamp; };\n'
            'extern const RomStamp g_romStamps[] = {\n' + rows + '    { nullptr, nullptr },\n};\n')


def library_c(core):
    """The file with what the library exports: the game's tables and the stamp"""
    c = CORES[core]
    export = f'EXPORT {c["export"]}\n' if c['export'] else ''   # (or the header exports it: core_nds)
    linkage = 'extern "C" ' if c.get('cxx') else ''             # (the same name as from C)
    return (f'/* written by tools/build_rom_code.py */\n#include "{c["header"]}"\n'
            '#ifdef _WIN32\n#define EXPORT __declspec(dllexport)\n'
            '#else\n#define EXPORT __attribute__((visibility("default")))\n#endif\n'
            f'{c["declare"]}\n{export}'
            f'{linkage}EXPORT const char recomp_rom_stamp[] = "{stamp(core)}";\n')


class Progress:
    def __init__(self, path):
        self.path = path

    def __call__(self, step, done, total, text):
        import build_game_code
        build_game_code.replace_text(self.path, f'{step} 2 {done} {total} {text}\n')


def holds_stamp(library, core):
    """Whether the library is there and was built from these sources"""
    try:
        with open(library, 'rb') as f:
            return stamp(core).encode() in f.read()
    except OSError:
        return False


def keep_only(note, now, *folders):
    """Objects compiled for something else than `now` go: the text of the file `note` says what those in the folders are for.
    Their dates alone don't tell: an update's files can be older than the objects a player's PC made before it (unpacked by
    hand they have the day they were packed, through the hub the minute they were downloaded). The note is changed last, so a
    build that is stopped here begins with this again, and one that is stopped later finds what it had compiled.
    Only the folders' own files: whatever a link or a junction in them leads to isn't ours. A folder that is one itself is where
    the build puts its objects."""
    try:
        with open(note, encoding='utf-8') as f:
            if f.read() == now:
                return
    except (OSError, ValueError):   # (none yet, or a damaged one)
        pass
    for folder in filter(os.path.isdir, folders):
        for name in os.listdir(folder):
            if name.endswith(('.o', '.o.d')):
                try:
                    os.remove(os.path.join(folder, name))
                except FileNotFoundError:   # (another build of the same game was faster)
                    pass
    with open(note, 'w', encoding='utf-8') as f:
        f.write(now)


def build(a, progress):
    import build_game_dll as dll
    import code_stamp
    problem = unusable(a.core)
    if problem:
        return problem
    core = CORES[a.core]
    if a.target not in core.get('targets', (a.target,)):
        return f"the {a.core} games' code can't be built for {a.target} yet"
    with open(a.rom, 'rb') as f:
        rom = f.read()
    work = os.path.abspath(a.work or a.out + '.build')
    gen, objs = os.path.join(work, 'generated'), os.path.join(work, 'objs')
    os.makedirs(gen, exist_ok=True)
    os.makedirs(objs, exist_ok=True)
    # (for the consoles that build by themselves too: OBJECTS are in this folder of theirs)
    keep_only(os.path.join(work, 'version.txt'), stamp(a.core), *(os.path.join(work, n) for n in OBJECTS))
    progress(1, 0, 0, "Reading the game's code")
    missed = a.missed if a.missed and os.path.exists(a.missed) else None
    if 'build' in core:
        out = os.path.abspath(a.out)
        os.makedirs(os.path.dirname(out), exist_ok=True)
        problem = core['build'](Job(os.path.abspath(a.rom), out, work, missed and os.path.abspath(missed), dll.find_llvm(a.llvm),
                                    a.target, max(1, a.jobs), progress, stamp(a.core)))
        # (it may have said nothing and written nothing, with a library from an older version still there)
        return problem or (None if holds_stamp(out, a.core) else "the game's code was not built (see the log)")
    files = core['recompile'](rom, gen, missed)
    entry = os.path.join(gen, 'library.cpp' if core.get('cxx') else 'library.c')
    write_if_changed(entry, library_c(a.core))
    files = [*files, entry]

    llvm = '' if os.environ.get('RECOMP_LLVM_DRIVER') else dll.find_llvm(a.llvm)
    clang_cmd, clang = dll.tool(llvm, 'clang')
    flags = [*(CXX_FLAGS if core.get('cxx') else FLAGS), *dll.TARGET[a.target], '-I' + os.path.join(ROOT, 'runtime'),
             '-I' + os.path.join(ROOT, 'runtime', os.path.dirname(core['header'])), *core.get('flags', ()),
             *core.get('target_flags', {}).get(a.target, ())]
    if os.environ.get('RECOMP_CLANG_RESOURCE_DIR'):
        flags += ['-resource-dir', os.environ['RECOMP_CLANG_RESOURCE_DIR']]
    std = core.get('std')
    cxx_flags = [*(f for f in flags if f != '-std=gnu11'), f'-std={std}', '-nostdinc++', '-fno-exceptions', '-fno-rtti', '-fno-threadsafe-statics']
    signature = hashlib.sha1('\n'.join([clang, *flags, *(cxx_flags if std else ())]).encode()).hexdigest()
    keep_only(os.path.join(objs, 'flags.sha1'), signature, objs)

    def obj_of(src):
        return os.path.join(objs, os.path.basename(src) + '.o')

    def compile_one(src):
        obj = obj_of(src)
        for attempt in range(3):   # (a compiler that crashed is tried again: build_game_dll.py)
            r = subprocess.run([*clang_cmd, *(cxx_flags if std and src.endswith('.cpp') else flags), '-MD', '-MF', obj + '.d', '-c', src, '-o', obj],
                               executable=clang, capture_output=True, text=True)
            if not dll.compiler_crashed(r.returncode, r.stderr) or attempt == 2:
                return src, r

    todo = [s for s in files if dll.stale(s, obj_of(s), obj_of(s) + '.d')]
    todo.sort(key=lambda s: -os.path.getsize(s))    # (the largest first: none of them begins when the rest is done)
    print(f'compiling {len(todo)} of {len(files)} files with {clang}', flush=True)
    progress(2, 0, len(todo), "Compiling the game's code")
    failed = 0
    with ThreadPoolExecutor(max(1, a.jobs)) as pool:
        for n, done in enumerate(as_completed([pool.submit(compile_one, s) for s in todo]), 1):
            src, r = done.result()
            progress(2, n, len(todo), "Compiling the game's code")
            if r.returncode:
                failed += 1
                print(f'{src}:\n{r.stderr[:3000]}', flush=True)
    if failed:
        return f'{failed} files failed to compile (see the log)'
    # (a check for a checkout: from a player's kit the header was there and the library is good)
    missing = () if code_stamp.kit_files(ROOT) else unlisted_headers(a.core, [obj_of(s) + '.d' for s in files])
    if missing:
        return f"CORES['{a.core}'] lacks {', '.join(missing)} (tools/build_rom_code.py)"

    out, tmp = os.path.abspath(a.out), os.path.abspath(a.out) + '.tmp'
    os.makedirs(os.path.dirname(out), exist_ok=True)
    rsp = os.path.join(objs, 'link.rsp')
    with open(rsp, 'w', encoding='utf-8') as f:
        f.write('\n'.join('"' + obj_of(s).replace('\\', '/') + '"' for s in files))
    # (the same linker and options as a big console's game: a Mach-O library on macOS, signed ad hoc)
    # (run_linker: lld in the library's folder, so a "%" in a folder's name does no harm; rsp holds full paths)
    cmd, linker = dll.link_command(llvm, a.target, tmp, ['@' + rsp])
    r = dll.run_linker(cmd, linker, tmp)
    if r.returncode:
        print((r.stdout + r.stderr)[:4000], flush=True)
        return 'linking the game\'s code failed (see the log)'
    dll.install(tmp, out)
    return None


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--stamps-cpp', metavar='FILE')
    ap.add_argument('--core', help=', '.join(sorted(CORES)))
    ap.add_argument('--rom')
    ap.add_argument('--out', help='the library to write (.dll / .so)')
    ap.add_argument('--missed')
    ap.add_argument('--work', help="the build's own files (default: <out>.build)")
    ap.add_argument('--progress')
    ap.add_argument('--status')
    ap.add_argument('--llvm', help='folder with clang and lld (default: as tools/build_game_dll.py finds it)')
    ap.add_argument('--jobs', type=int, default=max(1, min(4, (os.cpu_count() or 2) // 2)) if sys.platform == 'android'
                    else os.cpu_count() or 4)
    import build_game_dll
    # (the computer it runs on; a Mac's default was 'linux', whose ELF library macOS can't load)
    ap.add_argument('--target', choices=('windows', 'linux', 'android', 'macos'), default=build_game_dll.host_target())
    a = ap.parse_args()
    if a.stamps_cpp:
        write_if_changed(a.stamps_cpp, stamps_cpp())
        return 0
    if not (a.core and a.rom and a.out):
        ap.error('--core, --rom and --out are needed')
    import build_game_code
    t0 = time.time()
    try:
        problem = build(a, Progress(a.progress))
    except OSError as e:
        problem = f'{e.strerror or e} ({e.filename})' if e.filename else str(e)
    except ImportError as e:   # (a part of the recompiler that is only loaded when it is used)
        problem = cannot_build(e)
    if problem:
        print(f'build_rom_code: {problem}', flush=True)
        build_game_code.replace_text(a.status, f'failed {problem}\n')
        return 1
    print(f'built {a.out} in {time.time() - t0:.1f} s', flush=True)
    build_game_code.replace_text(a.status, f"ok Built the game's code in {time.time() - t0:.0f} s\n")
    return 0


if __name__ == '__main__':
    sys.exit(main())
