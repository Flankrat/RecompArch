# SPDX-License-Identifier: GPL-3.0-or-later
"""The build step of the Master System, the Game Gear and the SG-1000 (tools/build_rom_code.py): a cartridge's program as C files,
by tools/sms/recompile.py."""


def recompile(rom, out_dir, missed):
    from sms import recompile as sms
    try:
        files, found = sms.library(rom, 'game', out_dir, missed)
    except sms.BadFile as e:
        raise OSError(str(e))
    print(found, flush=True)
    return files


CORE = {
    'recompile': recompile,
    'header': 'retro_mesen/sms_game.h',
    'export': 'const SmsGame* recomp_sms_game(uint32_t abi) { return sms_game(abi); }',
    'declare': 'const SmsGame* sms_game(uint32_t abi);',
    'flags': (),
    'files': ('tools/sms/recompile.py', 'tools/sms/cart.py', 'tools/sms/flow.py', 'tools/z80/emit_blocks.py', 'tools/z80/flow.py',
              'tools/z80/isa.py', 'tools/z80/semantics.py', 'tools/cpu8/blocks.py',
              'runtime/retro_mesen/sms_game.h', 'runtime/retro_mesen/sms_code.h', 'runtime/retro_mesen/sms_library.h',
              'runtime/z80/z80_blocks.h', 'runtime/z80/z80_ops.h', 'runtime/z80/z80_state.h'),
}
