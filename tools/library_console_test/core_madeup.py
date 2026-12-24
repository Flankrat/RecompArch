# SPDX-License-Identifier: GPL-3.0-or-later
"""The made-up console's build step: a console's own file in tools/library_cores (tools/build_rom_code.py). Its game file is
"MADE-UP", a zero and four bytes of seed; the code made from it is C++. cmake -DRECOMP_MADEUP_CONSOLE=ON copies it there."""
import os

FOLDER = 'tools/library_console_test'


def recompile(rom, out_dir, missed):
    if len(rom) < 12 or rom[:8] != b'MADE-UP\0':
        raise OSError("This isn't a made-up game")
    from build_rom_code import write_if_changed
    path = os.path.join(out_dir, 'game.cpp')
    seed = int.from_bytes(rom[8:12], 'little')
    write_if_changed(path, f'''#include "madeup_game.h"
namespace {{ template <uint32_t Seed> uint32_t Step(uint32_t v) {{ return v * 1664525u + Seed; }} }}
extern "C" const MadeupGame* madeup_game() {{ static constexpr MadeupGame game = {{ 1, {seed}u, Step<{seed}u> }}; return &game; }}
''')
    print('1 function; 1 file', flush=True)
    return [path]


CORE = {
    'recompile': recompile,
    'std': 'gnu++20',
    'header': 'madeup_game.h',
    'export': 'const MadeupGame* recomp_madeup_game(void) { return madeup_game(); }',
    'declare': '',
    'flags': ('-I' + os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))), *FOLDER.split('/')),),
    'files': (f'{FOLDER}/madeup_game.h',),
}
