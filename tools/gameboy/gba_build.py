#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The Game Boy Advance's part of tools/build_rom_code.py: how a game file becomes C, what the library
exports, and which files the result depends on. That script's table of consoles (CORES) takes CORE from here.

Usage: python tools/gameboy/gba_build.py --rom <game.gba> --out <library> [--missed <list>] ...
  build_rom_code.py's own command line for this one console, whether or not its table lists it already.
"""
import os
import sys

TOOLS = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')
sys.path.insert(0, TOOLS)
from gameboy import gba_recomp  # noqa: E402

NAME = 'core_gba'
MARK = 0xB2             # every cartridge's header has 96 here; the console starts nothing without it


def check(rom):
    """Why this file can't be a game, in words for the player; None: it can (as runtime/gameboy/gba_console.c says it)"""
    if len(rom) < 0xC0:
        return 'this file is too small to be a Game Boy Advance game'
    if len(rom) > gba_recomp.MAX_ROM:
        return 'this file is too big to be a Game Boy Advance game (more than 32 MB)'
    if rom[MARK] != 0x96:
        return "this isn't a Game Boy Advance game: the mark every one has in its header is missing"
    return None


def game_boy_advance(rom, out_dir, missed):
    problem = check(rom)
    if problem:
        raise OSError(problem)
    files, code, groups = gba_recomp.recompile(rom, 'game', out_dir, gba_recomp.read_missed(missed) if missed else ())
    arm, thumb = code.counts()
    print(f'{len(code)} instructions in {len(groups)} functions ({arm} ARM, {thumb} Thumb); '
          f'{len(files)} files', flush=True)
    return files


CORE = {
    'recompile': game_boy_advance,
    'header': 'gameboy/gba_abi.h',
    'export': 'const GbaGame* recomp_gba_game(void) { return gba_game(); }',
    'declare': 'const GbaGame* gba_game(void);',
    'files': ('tools/gameboy/gba_build.py', 'tools/gameboy/gba_recomp.py', 'tools/blood_gba.py', 'tools/blood_arm.py', 'tools/blood_run.py',
              *(f'tools/arm/{name}.py' for name in ('emit_blocks', 'flow', 'isa', 'semantics', 'unwind')),
              'runtime/gameboy/gba_abi.h', 'runtime/arm/arm_ops.h', 'runtime/retro/retro_abi.h'),
}


def main():
    import build_rom_code
    build_rom_code.CORES[NAME] = CORE
    if '--core' not in sys.argv and '--help' not in sys.argv and '-h' not in sys.argv:
        sys.argv[1:1] = ['--core', NAME]
    return build_rom_code.main()


if __name__ == '__main__':
    sys.exit(main())
