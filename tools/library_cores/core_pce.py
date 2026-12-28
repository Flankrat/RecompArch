# SPDX-License-Identifier: GPL-3.0-or-later
"""The TurboGrafx-16's build step (tools/build_rom_code.py): a card's program as C files, by tools/pce/recompile.py."""


def recompile(rom, out_dir, missed):
    from pce import recompile as pce
    try:
        files, found = pce.library(rom, 'game', out_dir, missed)
    except pce.BadFile as e:
        raise OSError(str(e))
    print(found, flush=True)
    return files


CORE = {
    'recompile': recompile,
    'header': 'retro_mesen/pce_game.h',
    'export': 'const PceGame* recomp_pce_game(uint32_t abi) { return pce_game(abi); }',
    'declare': 'const PceGame* pce_game(uint32_t abi);',
    'flags': (),
    'files': ('tools/pce/recompile.py', 'tools/pce/card.py', 'tools/huc6280/emit_blocks.py', 'tools/huc6280/flow.py',
              'tools/huc6280/isa.py', 'tools/huc6280/semantics.py', 'tools/cpu8/blocks.py',
              'runtime/retro_mesen/pce_game.h', 'runtime/retro_mesen/pce_code.h', 'runtime/retro_mesen/pce_library.h',
              'runtime/huc6280/huc6280_blocks.h', 'runtime/huc6280/huc6280_ops.h', 'runtime/huc6280/huc6280_state.h'),
}
