# SPDX-License-Identifier: GPL-3.0-or-later
"""The PlayStation 2's build step (tools/build_rom_code.py, LIBRARY_CORES): a program file becomes C++, and that with the few files of
runtime/ps2 it calls the program's own library. There is no C++ library in the player's kit: runtime/ps2/kit stands in for it.

Code the translator doesn't find, or that isn't in the program's file, is interpreted; playing the game writes it down (found_code.bin beside
missed_code.txt, runtime/ps2/found_code.h), and the next build translates it too."""
import os
import subprocess
import sys

TOOLS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ROOT = os.path.dirname(TOOLS)
CALLED = ('ee_interp', 'ee_vu', 'vu')   # what the translated code can't do itself goes to these


def recompile(rom, out_dir, missed):
    sys.path[:0] = [p for p in (TOOLS, os.path.join(TOOLS, 'ps2')) if p not in sys.path]
    import build_library
    from build_rom_code import write_if_changed
    found = os.path.join(os.path.dirname(missed), 'found_code.bin') if missed else ''
    more = b''
    if os.path.isfile(found):
        with open(found, 'rb') as f:
            more = f.read()
    try:
        files, facts = build_library.generate(rom, more)
    except build_library.ee_translate.ElfError as e:
        raise OSError(str(e)) from e
    for name, text in files.items():
        write_if_changed(os.path.join(out_dir, name), text)
    for old in os.listdir(out_dir):
        if old.endswith('.cpp') and old not in files:
            os.remove(os.path.join(out_dir, old))
    print(', '.join(f'{v} {k}' for k, v in facts.items()), flush=True)
    return [*(os.path.join(out_dir, n) for n in files if n.endswith('.cpp')),
            *(os.path.join(ROOT, 'runtime', 'ps2', f'{n}.cpp') for n in CALLED), os.path.join(ROOT, 'runtime', 'ps2', 'kit', 'memory.cpp')]


FLAGS = tuple('-I' + os.path.join(ROOT, 'runtime', *p) for p in (('ps2', 'kit'), ('mips',), ()))


def build(job):
    """-> None, or a sentence for the player. An own one for build_library.compile_all: how much a game brings is known only after playing it."""
    import build_game_dll as dll
    import build_rom_code
    gen, objs = os.path.join(job.work, 'generated'), os.path.join(job.work, 'objs')
    os.makedirs(gen, exist_ok=True)
    with open(job.rom, 'rb') as f:
        files = recompile(f.read(), gen, job.missed)
    import build_library
    entry = os.path.join(job.work, 'export.cpp')
    build_rom_code.write_if_changed(entry, build_library.EXPORT + f'extern "C" EXPORT const char recomp_rom_stamp[] = "{job.stamp}";\n')
    files.append(entry)
    llvm = '' if os.environ.get('RECOMP_LLVM_DRIVER') else job.llvm
    clang, program = dll.tool(llvm, 'clang')
    flags = [*(f for f in build_rom_code.FLAGS if not f.startswith('-std=')), *dll.TARGET[job.target], *FLAGS, '-std=gnu++20', '-nostdinc++',
             '-fno-exceptions', '-fno-rtti', '-fno-threadsafe-statics']
    if os.environ.get('RECOMP_CLANG_RESOURCE_DIR'):
        flags += ['-resource-dir', os.environ['RECOMP_CLANG_RESOURCE_DIR']]
    objects, problem = build_library.compile_all(
        files, objs, lambda source: [*clang, *flags], job.jobs, version=job.stamp, say=lambda text: print(text, flush=True),
        progress=lambda done, total: job.progress(2, done, total, "Compiling the game's code"),
        run=lambda command, **k: subprocess.run(command, executable=program, **k))
    if problem:
        print(problem, flush=True)
        return problem.split('\n')[0] + ' (see the log)'
    import code_stamp
    # (a check for a checkout: from a player's kit the header was there and the library is good)
    missing = () if code_stamp.kit_files(ROOT) else build_rom_code.unlisted_headers('core_ps2', [o + '.d' for o in objects])
    if missing:
        return f"CORE lacks {', '.join(missing)} (tools/library_cores/core_ps2.py)"
    rsp = os.path.join(objs, 'link.rsp')
    with open(rsp, 'w', encoding='utf-8') as f:
        f.write('\n'.join('"' + os.path.abspath(o).replace('\\', '/') + '"' for o in objects))
    if job.target == 'windows':
        command, linker = dll.tool(llvm, 'lld-link')
        command += ['/dll', '/noentry', '/nodefaultlib', '/noimplib', '@' + rsp]
    else:
        command, linker = dll.tool(llvm, 'ld.lld')
        command += ['-shared', '-z', 'defs', '-z', 'now', *dll.LINK[job.target], '@' + rsp]
    r = dll.run_linker(command, linker, job.out + '.tmp')
    if r.returncode:
        print((r.stdout + r.stderr)[:4000], flush=True)
        return "linking the game's code failed (see the log)"
    dll.install(job.out + '.tmp', job.out)
    return None


CORE = {
    'build': build,
    'flags': FLAGS,
    'files': ('tools/build_game_dll.py', 'tools/code_stamp.py', 'tools/ps2/build_library.py', 'tools/ps2/ee_translate.py', 'tools/ps2/vu_translate.py',
              *(f'tools/mips/{n}.py' for n in ('__init__', 'emit', 'flow', 'isa', 'r5900', 'semantics')), 'tools/blood_run.py', 'tools/blood_mips.py',
              *(f'runtime/ps2/{n}.cpp' for n in CALLED), 'runtime/ps2/kit/memory.cpp', 'runtime/cpu/game_dll_stack_probe.h',
              *(f'runtime/ps2/kit/{n}' for n in ('algorithm', 'cstdint', 'cstring', 'type_traits')),
              *(f'runtime/ps2/{n}' for n in ('ee_float.h', 'ee_float4.h', 'ee_interp.h', 'ee_isa.inc', 'ee_mips.h', 'ee_ops.h', 'ee_wide.h',
                                             'ps2_game.h', 'vu.h', 'vu_built.h', 'vu_isa.inc', 'vu_ops.h')),
              'runtime/mips/mips_state.h', 'runtime/mips/mips_ops.h'),
}
