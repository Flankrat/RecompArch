# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/build_rom_code.py with made-up Game Boy, PlayStation and DS programs: the library it builds, the stamp in it,
what a second build compiles, and the note of missing code. Needs clang and lld (skipped without).

  python -m unittest discover -s tools/tests -v
"""
import ctypes
import os
import struct
import subprocess
import sys
import tempfile
import unittest

TOOLS = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')
sys.path.insert(0, TOOLS)
import build_game_dll  # noqa: E402
import build_rom_code  # noqa: E402
import stage_build_kit  # noqa: E402
from ps1 import exe  # noqa: E402


def program():
    """nop; jp 0150; at 0150: ld hl,0200; jp hl (what is at 0200 can't be seen from here)"""
    rom = bytearray(0x8000)
    rom[0x100:0x104] = bytes([0x00, 0xC3, 0x50, 0x01])
    rom[0x150:0x154] = bytes([0x21, 0x00, 0x02, 0xE9])
    rom[0x200:0x203] = bytes([0x3C, 0x18, 0xFD])   # inc a; jr 0200
    return bytes(rom)


def playstation_program():
    """addiu $2, $0, 5; jal 80010014; nop; loop: j loop; nop; at 80010014: jr $31; addiu $2, $2, 1"""
    words = [0x24020005, 0x0C004005, 0, 0x08004003, 0, 0x03E00008, 0x24420001]
    return exe.build(0x80010000, 0x80010000, struct.pack(f'<{len(words)}I', *words))


class Piece(ctypes.Structure):   # (runtime/mips/mips_state.h MipsPiece, as far as it is read here)
    _fields_ = [('name', ctypes.c_char_p), *[(n, ctypes.c_void_p) for n in ('base', 'funcs', 'ranges', 'sorted')],
                ('entries', ctypes.POINTER(ctypes.c_uint32 * 2)), ('func_count', ctypes.c_uint32), ('range_count', ctypes.c_uint32),
                ('entry_count', ctypes.c_uint32)]


class Library(ctypes.Structure):   # (runtime/ps1/ps1_play.h Ps1Library)
    _fields_ = [('abi', ctypes.c_uint32), ('count', ctypes.c_uint32), ('pieces', ctypes.POINTER(ctypes.POINTER(Piece)))]


def have_tools():
    try:
        llvm = build_game_dll.find_llvm(None)
    except SystemExit:
        return False
    linker = 'lld-link' if os.name == 'nt' else 'ld.lld'
    return all(os.path.exists(build_game_dll.tool(llvm, t)[1]) for t in ('clang', linker))


class StampTest(unittest.TestCase):
    def test_every_file_is_there_and_in_the_build_kit(self):
        root = os.path.join(TOOLS, '..')
        kit = stage_build_kit.kit_files()
        for rel in build_rom_code.kit_files():
            self.assertTrue(os.path.exists(os.path.join(root, *rel.split('/'))), rel)
            self.assertIn(rel, kit)
        self.assertEqual(len(kit), len(set(kit)))

    def test_the_table_holds_every_core(self):
        text = build_rom_code.stamps_cpp()
        for core in build_rom_code.CORES:
            self.assertIn(f'{{ "{core}", "{build_rom_code.stamp(core)}" }}', text)


@unittest.skipUnless(have_tools(), 'no clang and lld here')
class BuildTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        self.addCleanup(tmp.cleanup)
        self.dir = tmp.name
        self.rom = os.path.join(self.dir, 'rom.bin')
        with open(self.rom, 'wb') as f:
            f.write(program())

    def build(self, n, core='core_gb'):
        # (a library of its own each time: a loaded one stays loaded)
        out = os.path.join(self.dir, f'game{n}' + ('.dll' if os.name == 'nt' else '.so'))
        status = os.path.join(self.dir, 'status')
        r = subprocess.run([sys.executable, os.path.join(TOOLS, 'build_rom_code.py'), '--core', core, '--rom', self.rom,
                            '--out', out, '--work', os.path.join(self.dir, 'build'), '--status', status,
                            '--missed', os.path.join(self.dir, 'missed_code.txt')], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        with open(status, encoding='utf-8') as f:
            self.assertTrue(f.read().startswith('ok '))
        return out, r.stdout

    @staticmethod
    def functions(out):
        lib = ctypes.CDLL(out)
        lib.recomp_gb_game.restype = ctypes.POINTER(ctypes.c_uint32 * 4)
        return list(lib.recomp_gb_game().contents)

    def test_build_again_and_with_missing_code(self):
        out, log = self.build(1)
        self.assertIn('compiling 3 of 3 files', log)
        abi, size, _, count = self.functions(out)
        self.assertEqual((abi, size), (2, 0x8000))
        with open(out, 'rb') as f:
            self.assertIn(build_rom_code.stamp('core_gb').encode(), f.read())
        _, log = self.build(2)
        self.assertIn('compiling 0 of 3 files', log)
        # what the game ran at 0200 was noted: now it is compiled too
        with open(os.path.join(self.dir, 'missed_code.txt'), 'w') as f:
            f.write('sm83 rom 200 0\n')
        out, log = self.build(3)
        self.assertNotIn('compiling 0', log)
        self.assertGreater(self.functions(out)[3], count)

    def test_a_playstation_program(self):
        with open(self.rom, 'wb') as f:
            f.write(playstation_program())
        out, log = self.build(1, 'core_ps1')
        self.assertIn('2 functions', log)
        lib = ctypes.CDLL(out)
        lib.recomp_ps1_game.restype = ctypes.POINTER(Library)
        lib.recomp_ps1_game.argtypes = [ctypes.c_uint32]
        library = lib.recomp_ps1_game(1).contents
        self.assertEqual((library.abi, library.count), (1, 1))
        piece = library.pieces[0].contents
        self.assertEqual((piece.name, piece.func_count), (b'main', 2))
        entries = {piece.entries[i][0] & 0x1FFFFFFF for i in range(piece.entry_count)}
        self.assertLessEqual({0x10000, 0x1000C, 0x10014}, entries)   # the start, where the call comes back to, the function
        with open(out, 'rb') as f:
            self.assertIn(build_rom_code.stamp('core_ps1').encode(), f.read())
        self.assertIn('compiling 0 of', self.build(2, 'core_ps1')[1])

    def test_a_ds_program(self):
        # (one of recomparch_nds_test's own programs: C++ built without any C++ library, melonDS's objects through
        # runtime/nds/library/nds_view.h; what it does with a console is that test's part "game library")
        sys.path.insert(0, os.path.join(TOOLS, 'nds_test'))
        import make_code
        import make_programs
        words = make_code.OWN_CODE['smc_call']
        with open(self.rom, 'wb') as f:
            f.write(make_programs.rom('smc_call', struct.pack(f'<{len(words)}I', *words), struct.pack('<I', make_code.LOOP)))
        out, log = self.build(1, 'core_nds')
        self.assertIn('functions', log)
        entry = ctypes.CDLL(out).recomp_nds_game
        entry.restype, entry.argtypes = ctypes.c_void_p, [ctypes.c_uint32, ctypes.c_uint64, ctypes.c_void_p]
        self.assertIsNone(entry(1, 0, None))   # (another layout and no table: refused before anything is used)
        with open(out, 'rb') as f:
            self.assertIn(build_rom_code.stamp('core_nds').encode(), f.read())
        self.assertIn('compiling 0 of', self.build(2, 'core_nds')[1])

    def test_a_damaged_playstation_program_is_said(self):
        whole = playstation_program()
        for damaged in (whole[:-1], whole[:0x7FF], b'PS-X EXF' + whole[8:]):
            with open(self.rom, 'wb') as f:
                f.write(damaged)
            status = os.path.join(self.dir, 'status')
            r = subprocess.run([sys.executable, os.path.join(TOOLS, 'build_rom_code.py'), '--core', 'core_ps1', '--rom', self.rom,
                                '--out', os.path.join(self.dir, 'g.dll'), '--status', status], capture_output=True, text=True)
            self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
            self.assertNotIn('Traceback', r.stderr)
            with open(status, encoding='utf-8') as f:
                self.assertRegex(f.read(), 'failed This .*PlayStation program')

    def test_a_file_that_is_not_there_is_said(self):
        status = os.path.join(self.dir, 'status')
        r = subprocess.run([sys.executable, os.path.join(TOOLS, 'build_rom_code.py'), '--core', 'core_gb', '--rom',
                            self.rom + 'x', '--out', os.path.join(self.dir, 'g.dll'), '--status', status],
                           capture_output=True, text=True)
        self.assertEqual(r.returncode, 1)
        with open(status, encoding='utf-8') as f:
            self.assertTrue(f.read().startswith('failed '))


if __name__ == '__main__':
    unittest.main()
