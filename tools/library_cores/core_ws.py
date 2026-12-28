# SPDX-License-Identifier: GPL-3.0-or-later
"""The WonderSwan's build step (tools/build_rom_code.py, CORES): its game files become C with tools/ws/recompile.py."""


def wonderswan(rom, out_dir, missed):
    from ws import recompile
    try:
        files, found = recompile.library(rom, 'game', out_dir, missed)
    except ValueError as e:
        raise OSError(str(e))
    print(found, flush=True)
    return files


CORE = {
    'recompile': wonderswan,
    'header': 'retro_mesen/ws_game.h',
    'export': 'const WsGame* recomp_ws_game(uint32_t abi) { return ws_game(abi); }',
    'declare': 'const WsGame* ws_game(uint32_t abi);',
    'files': ('tools/ws/recompile.py', *(f'tools/v30mz/{n}.py' for n in ('isa', 'flow', 'semantics', 'emit_blocks')),
              *(f'runtime/v30mz/v30mz_{n}.h' for n in ('state', 'ops', 'blocks')),
              *(f'runtime/retro_mesen/ws_{n}.h' for n in ('code', 'game', 'library'))),
}
