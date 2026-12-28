# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/gameboy/gba_build.py with programs of our own: the library it builds and what that exports, a second build, code
that a game noted as missing, files that aren't games, and that the player's build kit gets every file it needs.
What the compiled code does is checked by recomparch_gba_test and recomparch_gba_family_test.

  python -m unittest discover -s tools/tests -v
"""
import ctypes
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
import zlib

TOOLS = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')
ROOT = os.path.join(TOOLS, '..')
sys.path.insert(0, TOOLS)
import build_game_dll  # noqa: E402
import build_rom_code  # noqa: E402
from gameboy import gba_build, gba_recomp  # noqa: E402
from gba_test import family_programs  # noqa: E402


class Func(ctypes.Structure):       # (runtime/retro/retro_abi.h RetroFunc)
    _fields_ = [('fn', ctypes.c_void_p), ('place', ctypes.POINTER(ctypes.c_uint32)), ('state', ctypes.c_void_p), ('count', ctypes.c_uint32)]


class Game(ctypes.Structure):       # (runtime/gameboy/gba_abi.h GbaGame)
    _fields_ = [(n, ctypes.c_uint32) for n in ('abi', 'rom_size', 'rom_crc32', 'func_count')]
    _fields_ += [('funcs', ctypes.POINTER(ctypes.POINTER(Func))), ('instructions', ctypes.c_uint32)]


def have_tools():
    try:
        llvm = build_game_dll.find_llvm(None)
    except SystemExit:
        return False
    linker = 'lld-link' if os.name == 'nt' else 'ld.lld'
    return all(os.path.exists(build_game_dll.tool(llvm, t)[1]) for t in ('clang', linker))


class FileTest(unittest.TestCase):
    def test_what_is_a_game(self):
        rom = family_programs.plain()
        self.assertIsNone(gba_build.check(rom))
        self.assertIn('too small', gba_build.check(rom[:0xBF]))
        self.assertIn('mark', gba_build.check(rom[:0xB2] + b'\0' + rom[0xB3:]))
        self.assertIn('too big', gba_build.check(rom + bytes(gba_recomp.MAX_ROM)))

    def test_the_programs_headers_are_right(self):
        """(the hub asks for the header's checksum, and the console maker's picture is never in one)"""
        for name, make in family_programs.PROGRAMS.items():
            rom = make()
            self.assertEqual((0x19 + sum(rom[0xA0:0xBE])) & 0xFF, 0, name)
            self.assertEqual(rom[4:0xA0], bytes(0x9C), name)

    def test_the_kit_holds_every_file(self):
        """The recompiler runs with nothing but the files CORE names"""
        with tempfile.TemporaryDirectory() as tmp:
            for rel in gba_build.CORE['files']:
                to = os.path.join(tmp, *rel.split('/'))
                os.makedirs(os.path.dirname(to), exist_ok=True)
                shutil.copyfile(os.path.join(ROOT, *rel.split('/')), to)
            rom = os.path.join(tmp, 'rom.bin')
            with open(rom, 'wb') as f:
                f.write(family_programs.wait())
            code = ('import sys; sys.path.insert(0, sys.argv[1]); from gameboy import gba_build; '
                    'print(len(gba_build.game_boy_advance(open(sys.argv[2], "rb").read(), sys.argv[3], None)))')
            r = subprocess.run([sys.executable, '-I', '-c', code, os.path.join(tmp, 'tools'), rom, os.path.join(tmp, 'out')],
                               capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            # and the C code includes nothing else
            for rel in gba_build.CORE['files']:
                if rel.endswith('.h'):
                    with open(os.path.join(ROOT, *rel.split('/')), encoding='utf-8') as f:
                        for line in f:
                            if line.startswith('#include "'):
                                header = os.path.normpath(os.path.join(os.path.dirname(rel), line.split('"')[1])).replace(os.sep, '/')
                                self.assertIn(header, gba_build.CORE['files'])


@unittest.skipUnless(have_tools(), 'no clang and lld here')
class BuildTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        self.addCleanup(tmp.cleanup)
        self.dir = tmp.name

    def build(self, n, rom, missed=None):
        path = os.path.join(self.dir, 'rom.bin')
        with open(path, 'wb') as f:
            f.write(rom)
        if missed is not None:
            with open(os.path.join(self.dir, 'missed_code.txt'), 'w', encoding='utf-8') as f:
                f.write(missed)
        # (a library of its own each time: a loaded one stays loaded)
        out = os.path.join(self.dir, f'game{n}' + ('.dll' if os.name == 'nt' else '.so'))
        r = subprocess.run([sys.executable, os.path.join(TOOLS, 'gameboy', 'gba_build.py'), '--rom', path, '--out', out,
                            '--work', os.path.join(self.dir, 'build'), '--missed', os.path.join(self.dir, 'missed_code.txt'),
                            '--status', os.path.join(self.dir, 'status')], capture_output=True, text=True)
        return out, r

    def places(self, out):
        """Every compiled instruction's place, by the library's own tables"""
        lib = ctypes.CDLL(out)
        lib.recomp_gba_game.restype = ctypes.POINTER(Game)
        game = lib.recomp_gba_game().contents
        found = {f.place[i] for k in range(game.func_count) for f in [game.funcs[k].contents] for i in range(f.count)}
        self.assertEqual(len(found), game.instructions)
        return game, found

    def test_build_again_and_with_missing_code(self):
        rom = family_programs.hidden()
        out, r = self.build(1, rom)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        game, found = self.places(out)
        self.assertEqual((game.abi, game.rom_size, game.rom_crc32), (1, len(rom), zlib.crc32(rom)))
        build_rom_code.CORES.setdefault(gba_build.NAME, gba_build.CORE)
        with open(out, 'rb') as f:
            self.assertIn(build_rom_code.stamp(gba_build.NAME).encode(), f.read())
        self.assertIn('compiling 0 of', self.build(2, rom)[1].stdout)
        # the code behind the jump nobody can see, as the running game would note it (lines that say nothing are passed over)
        body = 0x12C
        self.assertNotIn(body, found)
        out, r = self.build(3, rom, f'# a note\narm7 rom {body:x} 0\narm7 rom zz 0\nsm83 rom 100 0\narm7 rom ffffffff 1\n')
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        _, more = self.places(out)
        self.assertIn(body, more)
        self.assertLess(len(found), len(more))

    def test_a_file_that_is_no_game(self):
        out, r = self.build(4, bytes(0x1000))
        self.assertEqual(r.returncode, 1)
        self.assertIn("isn't a Game Boy Advance game", r.stdout)
        self.assertFalse(os.path.exists(out))
        with open(os.path.join(self.dir, 'status'), encoding='utf-8') as f:
            self.assertTrue(f.read().startswith('failed '))


if __name__ == '__main__':
    unittest.main()
