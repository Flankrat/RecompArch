# SPDX-License-Identifier: GPL-3.0-or-later
"""The PlayStation 2's build step (tools/build_rom_code.py, LIBRARY_CORES): a program file becomes C++, and that with the few files of
runtime/ps2 it calls the program's own library. There is no C++ library in the player's kit: runtime/ps2/kit stands in for it.

Code the translator doesn't find, or that isn't in the program's file, is interpreted; playing the game writes it down (found_code.bin beside
missed_code.txt, runtime/ps2/found_code.h), and the next build translates it too."""
import os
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


CORE = {
    'recompile': recompile,
    'std': 'gnu++20',
    'header': 'ps2/ps2_game.h',
    'export': 'const Ps2Library* recomp_ps2_game(uint32_t abi) { (void)abi; return ps2_library(); }',
    'declare': 'const Ps2Library* ps2_library(void);',
    'flags': tuple('-I' + os.path.join(ROOT, 'runtime', *p) for p in (('ps2', 'kit'), ('mips',))),
    'files': ('tools/ps2/build_library.py', 'tools/ps2/ee_translate.py', 'tools/ps2/vu_translate.py',
              *(f'tools/mips/{n}.py' for n in ('__init__', 'emit', 'flow', 'isa', 'r5900', 'semantics')),
              *(f'runtime/ps2/{n}.cpp' for n in CALLED), 'runtime/ps2/kit/memory.cpp', 'runtime/cpu/game_dll_stack_probe.h',
              *(f'runtime/ps2/kit/{n}' for n in ('algorithm', 'cstdint', 'cstring', 'type_traits')),
              *(f'runtime/ps2/{n}' for n in ('ee_float.h', 'ee_float4.h', 'ee_interp.h', 'ee_isa.inc', 'ee_mips.h', 'ee_ops.h', 'ee_wide.h',
                                             'ps2_game.h', 'vu.h', 'vu_built.h', 'vu_isa.inc', 'vu_ops.h')),
              'runtime/mips/mips_state.h', 'runtime/mips/mips_ops.h'),
}
