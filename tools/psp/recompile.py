#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""A PSP game's code as C, for the library the running console loads (families/psp/compiled.cpp).

  python tools/psp/recompile.py --out LIBRARY [--missed FILE] [--work FOLDER] [--llvm FOLDER] [--jobs N] [--target SYSTEM] PROGRAM [MODULE...]

PROGRAM  a package (EBOOT.PBP) or a plain program (PRX, ELF). MODULE: modules it loads while it runs
--missed what earlier sessions ran without compiled code ("module address" a line: psp_play's missed=FILE)

library() is what the hub's build step uses (tools/build_rom_code.py, docs there). Each module becomes one
piece of code with a name of its own; code_table() lists them under the names the console reads from the files.
"""
import argparse
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
if os.path.dirname(HERE) not in sys.path:
    sys.path.insert(0, os.path.dirname(HERE))

from mips import emit                       # noqa: E402
from psp import pbp, program, prx           # noqa: E402

ABI = 1         # PSP_LIBRARY_ABI (runtime/psp/psp_cpu.h)


def read(data):
    """The program in a file's bytes, as prx.py places it. OSError with a sentence for the player when it can't be used."""
    try:
        if data[:4] == b'\0PBP':
            parts = pbp.read(data)
            if 'DATA.PSP' not in parts:
                raise OSError('The PBP package holds no program.')
            data = parts['DATA.PSP']
        return prx.load(data)
    except (pbp.PackageError, prx.ProgramError) as error:
        raise OSError(str(error)) from error


def missed_places(text):
    """{module name: addresses} from a list of missed places; a line that isn't one is skipped."""
    out = {}
    for line in text.splitlines():
        name, _, address = line.rpartition(' ')
        if re.fullmatch('[0-9a-f]{8}', address):
            out.setdefault(name, set()).add(int(address, 16))
    return out


def _c_text(text):
    return '"' + ''.join(c if c.isalnum() and c.isascii() or c in '_- .' else f'\\{b:03o}' for c in text for b in c.encode('latin-1', 'replace')) + '"'


def code_table(rows):
    """library(), as C: rows of (module name, address of its info block, its start, its size, piece's name)."""
    return ('/* written by tools/psp/recompile.py */\n#include "psp/psp_cpu.h"\n'
            # (on Windows compilers ask for this name wherever floats are used; the C library that has it isn't there)
            '#ifdef _WIN32\nint _fltused;\n#endif\n'
            + ''.join(f'extern const MipsPiece mips_piece_{piece};\n' for *_, piece in rows)
            + 'static const PspModuleCode modules[] = {\n'
            + ''.join(f'    {{ {_c_text(name)}, 0x{info:08X}u, 0x{start:08X}u, 0x{size:X}u, &mips_piece_{piece} }},\n' for name, info, start, size, piece in rows)
            + f'}};\nstatic const PspLibrary library = {{ PSP_LIBRARY_ABI, {len(rows)}, modules }};\n'
            'const PspLibrary* psp_game_code(uint32_t abi) { return abi == PSP_LIBRARY_ABI ? &library : 0; }\n')


def write(datas, missed=None, per_file=100):
    """({file name: text}, a sentence about what was found) for a program and its modules (bytes)."""
    places = missed_places(missed or '')
    files, rows, functions, words = {}, [], 0, 0
    for n, data in enumerate(datas):
        module = read(data)
        if not module.info:
            continue
        found = program.find(module, places.get(module.name, ()))
        name = f'm{n}'
        files.update(emit.write(found, name, bus='psp/psp_cpu.h', per_file=per_file, check='block'))
        rows.append((module.name, module.info, module.start, len(module.image), name))
        functions += len(found.functions)
        words += sum(hi - lo for f in found.functions for lo, hi in f.ranges()) // 4
    if not rows:
        raise OSError('The file holds no program.')
    files['modules.c'] = code_table(rows)
    return files, f'{words} instructions in {functions} functions of {len(rows)} module(s); {sum(f.endswith(".c") for f in files)} files'


def library(rom, out_dir, missed=None):
    """For tools/build_rom_code.py: writes the C files of a game file's bytes, returns their paths and what was found."""
    text = None
    if missed:
        with open(missed, encoding='utf-8', errors='replace') as f:
            text = f.read()
    files, found = write([rom], text)
    return save(files, out_dir), found


def save(files, out_dir):
    paths = []
    for name, text in files.items():
        path = os.path.join(out_dir, name)
        try:
            with open(path, encoding='utf-8') as f:
                same = f.read() == text
        except OSError:
            same = False
        if not same:
            with open(path, 'w', encoding='utf-8', newline='\n') as f:
                f.write(text)
        if name.endswith('.c'):
            paths.append(path)
    return paths


FILES = (*(f'tools/psp/{n}.py' for n in ('prx', 'pbp', 'program', 'recompile')),
         *(f'tools/mips/{n}.py' for n in ('__init__', 'isa', 'semantics', 'flow', 'emit', 'allegrex', 'vfpu')),
         'tools/blood_run.py', 'tools/blood_mips.py',
         *(f'runtime/mips/mips_{n}.h' for n in ('state', 'ops')),
         *(f'runtime/psp/{n}.h' for n in ('psp_cpu', 'allegrex_ops', 'fpu_ops', 'vfpu_ops', 'vfpu_math')))


def _recompile(rom, out_dir, missed):
    files, found = library(rom, out_dir, missed)
    print(found, flush=True)
    return files


# The console's entry for the build step (tools/build_rom_code.py CORES)
CORE = {
    'recompile': _recompile,
    'header': 'psp/psp_cpu.h',
    'export': 'const PspLibrary* recomp_psp_game(uint32_t abi) { return psp_game_code(abi); }',
    'declare': 'const PspLibrary* psp_game_code(uint32_t abi);',
    'flags': ('-I' + os.path.join(os.path.dirname(os.path.dirname(HERE)), 'runtime', 'mips'),),
    'files': FILES,
}


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('program')
    ap.add_argument('modules', nargs='*')
    ap.add_argument('--out', required=True)
    ap.add_argument('--missed')
    ap.add_argument('--work')
    ap.add_argument('--llvm')
    ap.add_argument('--target', help='windows, linux or android (default: this PC)')
    ap.add_argument('--jobs', type=int, default=4)
    a = ap.parse_args()
    import build_rom_code as build

    def all_of_them(rom, out_dir, missed):
        datas = [rom]
        for name in a.modules:
            with open(name, 'rb') as f:
                datas.append(f.read())
        text = None
        if missed:
            with open(missed, encoding='utf-8', errors='replace') as f:
                text = f.read()
        files, found = write(datas, text)
        print(found, flush=True)
        return save(files, out_dir)
    build.CORES = {**build.CORES, 'core_psp': {**CORE, 'recompile': all_of_them}}
    sys.argv = ['build_rom_code.py', '--core', 'core_psp', '--rom', a.program, '--out', a.out, '--jobs', str(a.jobs),
                *(x for option, value in (('--missed', a.missed), ('--work', a.work), ('--llvm', a.llvm), ('--target', a.target)) if value for x in (option, value))]
    return build.main()


if __name__ == '__main__':
    sys.exit(main())
