# SPDX-License-Identifier: GPL-3.0-or-later
"""The Nintendo 64's build step (tools/build_rom_code.py): a cartridge's program as C files, by tools/n64/recompile.py."""
import os

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))


def recompile(rom, out_dir, missed):
    from n64 import recompile as n64
    try:
        files, found = n64.library(rom, 'game', out_dir, missed)
    except n64.NotARom as e:
        raise OSError(str(e))
    print(found, flush=True)
    return files


CORE = {
    'recompile': recompile,
    'header': 'n64_library.h',
    'export': 'const N64Game* recomp_n64_game(uint32_t abi) { return n64_game(abi); }',
    'declare': 'const N64Game* n64_game(uint32_t abi);',
    'flags': ('-I' + os.path.join(ROOT, 'runtime', 'n64'), '-I' + os.path.join(ROOT, 'runtime', 'n64', 'library')),
    'files': (*(f'tools/n64/{n}.py' for n in ('recompile', 'n64_rom', 'homebrew')),
              *(f'tools/mips/{n}.py' for n in ('__init__', 'isa', 'flow', 'semantics', 'emit', 'vr4300', 'n64_code', 'n64_finder', 'n64_emit')),
              'tools/blood_run.py', 'tools/blood_mips.py',
              *(f'runtime/n64/{n}.h' for n in ('n64_library', 'vr4300_run', 'vr4300_ops', 'library/string'))),
}
