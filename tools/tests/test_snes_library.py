# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/snes/library.py with made-up SNES programs: the C files of a game's library, the list of missed code, and (once
tools/build_rom_code.py knows core_snes, with clang and lld) the library itself.

  python -m unittest discover -s tools/tests -p test_snes_library.py -v
"""
import ctypes
import os
import re
import subprocess
import sys
import tempfile
import unittest
import zlib

TOOLS = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')
sys.path.insert(0, TOOLS)
sys.path.insert(0, os.path.join(TOOLS, 'snes_test'))
import build_game_dll  # noqa: E402
import build_rom_code  # noqa: E402
import make_family  # noqa: E402
import make_machine  # noqa: E402
# (the NES's test programs have a file of the same name: a later test in the same process must get that one)
del sys.modules['make_machine']
from snes import cartridge, library  # noqa: E402
from w65816 import emit_blocks  # noqa: E402


def read(path):
    with open(path, encoding='utf-8') as f:
        return f.read()


def two_banks():
    """64 KB: at 00:8000 a jump to 01:8000; there JMP ($0010): where that leads can't be seen. At 01:9000 code nothing points to."""
    rom = bytearray([0xDB]) * 0x10000
    rom[0:4] = bytes([0x5C, 0x00, 0x80, 0x01])                       # JML 018000
    rom[0x8000:0x8003] = bytes([0x6C, 0x10, 0x00])                   # JMP (0010)
    rom[0x9000:0x9004] = bytes([0xE8, 0xE8, 0x80, 0xFC])             # INX, INX, BRA back
    rom[0x7FC0:0x7FE0] = b'TWO BANKS            ' + bytes([0x20, 0, 6, 0, 1, 0, 0, 0xFF, 0xFF, 0, 0])
    for at in range(0x7FE0, 0x8000, 2):
        rom[at:at + 2] = b'\0\0'                                     # (no interrupts)
    rom[0x7FFC:0x7FFE] = bytes([0x00, 0x80])
    return bytes(rom)


class LibraryTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        self.addCleanup(tmp.cleanup)
        self.dir = tmp.name
        self.missed = os.path.join(self.dir, 'missed_code.txt')

    def make(self, rom, missed=None):
        files, found = library.library(rom, 'game', os.path.join(self.dir, 'gen'), missed)
        return {os.path.basename(f): read(f) for f in files}, found

    def places(self, texts):
        """The table's rows: place -> function"""
        return {int(a, 16): fn for a, fn in re.findall(r'^    \{0x([0-9A-F]+)u, (f_\w+), ', texts['game_index.c'], re.M)}

    def test_a_file_for_each_8_kb(self):
        rom = two_banks()
        texts, found = self.make(rom)
        self.assertEqual(sorted(texts), ['game_004.c', 'game_00C.c', 'game_index.c'])
        self.assertIn('LoROM cartridge, 64 KB', found)
        rows = self.places(texts)
        self.assertEqual(set(rows), {0x7008000, 0x7018000})
        for key, fn in rows.items():      # every function is in the file of its place, and declared once in the index
            self.assertIn('HIDDEN void %s(W65816* c)\n{' % fn, texts['game_%03X.c' % ((key & 0xFFFFFF) >> 13)])
            self.assertEqual(texts['game_index.c'].count('HIDDEN void %s(W65816* c);' % fn), 1)
        self.assertIn('SNES_LIBRARY_ABI, %d, 0x%08Xu, 2, s_blocks' % (len(rom), zlib.crc32(rom)), texts['game_index.c'])

    def test_the_same_code_as_in_the_program(self):
        """Nothing but the frame differs from emit_blocks.write, whose code the machine test compares with the interpreter"""
        rom, _ = make_family.family_game()
        texts, _ = self.make(rom)
        cart = cartridge.read(rom)
        from w65816 import flow
        whole = emit_blocks.write('f', flow.find_code(cart.read_byte, library.entries(cart)), cart.read_byte)
        own = ''.join(t[len(library.HEAD):] for n, t in sorted(texts.items()) if n != 'game_index.c')
        self.assertEqual(own.replace('HIDDEN void', 'static void').split(), whole[:whole.index('static const W65816Block')].split())
        rows = re.compile(r'\{0x[0-9A-F]+u, f_\w+, 0x[0-9A-F]+u, \d+, 0x[0-9A-F]{8}u\}')
        self.assertEqual(rows.findall(texts['game_index.c']), rows.findall(whole))

    def test_missed_places(self):
        rom = two_banks()
        with open(self.missed, 'w', encoding='utf-8') as f:
            f.write('w65816 rom 19000 1\nw65816 rom 19000 1\n')
        self.assertIn(0x1019000, self.places(self.make(rom, self.missed)[0]))
        plain = self.places(self.make(rom)[0])
        # lines nobody can read, another processor's, an address without a program, widths there are not: left out
        with open(self.missed, 'wb') as f:
            f.write(b'w65816 rom x 1\nw65816 rom 19000\nspc700 rom 19000 1\nw65816 ram 19000 1\nw65816 rom 7E2000 1\nw65816 rom 19000 5\n'
                    b'w65816 rom 19000 8\nw65816 rom -1 1\nw65816 rom ffffffffff 1\n\xff\xfe\x00 rom 19000 1\n')
        self.assertEqual(self.places(self.make(rom, self.missed)[0]), plain)
        self.assertEqual(library.read_list(os.path.join(self.dir, 'none.txt')), '')

    def test_other_files_and_chips(self):
        for bad in (b'', b'\0' * 100, bytes([7]) * 0x8000):
            with self.assertRaisesRegex(ValueError, "doesn't look like a Super Nintendo game"):
                self.make(bad)
        self.assertIn('superfx', self.make(make_machine.superfx())[1])
        # a copier's 512 bytes in front: the same code, but the library is for this file
        rom = two_banks()
        plain, copied = self.make(rom)[0], self.make(bytes(512) + rom)[0]
        self.assertEqual(plain['game_004.c'], copied['game_004.c'])
        self.assertIn('SNES_LIBRARY_ABI, %d, 0x%08Xu' % (len(rom) + 512, zlib.crc32(bytes(512) + rom)), copied['game_index.c'])

    def test_files_that_stay_the_same_are_left_alone(self):
        rom = two_banks()
        self.make(rom)
        path = os.path.join(self.dir, 'gen', 'game_004.c')
        os.utime(path, (1, 1))
        with open(self.missed, 'w', encoding='utf-8') as f:
            f.write('w65816 rom 19000 1\n')
        self.make(rom, self.missed)
        self.assertEqual(os.stat(path).st_mtime, 1)


class NamesTest(unittest.TestCase):
    def test_classes_the_nes_has_too_are_renamed(self):
        """MesenCE's helper classes, written for the SNES (mesen_rest.h) and for the NES and the WonderSwan (mesen_shared.h), have the same
        names and other contents. The linker would keep one of each for all of them and say nothing."""
        root = os.path.join(TOOLS, '..')

        def classes(name):
            return set(re.findall(r'^(?:class|struct) (\w+)[^;]*$', read(os.path.join(root, 'runtime', 'retro_mesen', name)), re.M))
        both = classes('mesen_rest.h') & (classes('mesen_shared.h') | classes('nes_rest.h') | classes('nes_left_out.h') | classes('ws_rest.h'))
        cmake = read(os.path.join(root, 'cmake', 'snes_family.cmake'))
        self.assertLessEqual(both, set(re.search(r'set\(SNES_OWN_NAMES ([^)]*)\)', cmake).group(1).split()))
        self.assertIn('target_compile_definitions(retro_mesen PRIVATE ${name}=Snes${name})', cmake)


def have_tools():
    try:
        llvm = build_game_dll.find_llvm(None)
    except SystemExit:
        return False
    linker = 'lld-link' if os.name == 'nt' else 'ld.lld'
    return all(os.path.exists(build_game_dll.tool(llvm, t)[1]) for t in ('clang', linker))


@unittest.skipUnless('core_snes' in build_rom_code.CORES, 'tools/build_rom_code.py has no core_snes yet')
@unittest.skipUnless(have_tools(), 'no clang and lld here')
class BuildTest(unittest.TestCase):
    def test_a_library(self):
        class Game(ctypes.Structure):   # (runtime/retro_mesen/snes_library.h SnesGame)
            _fields_ = [(n, ctypes.c_uint32) for n in ('abi', 'size', 'crc', 'count')] + [('blocks', ctypes.c_void_p),
                                                                                         ('instructions', ctypes.POINTER(ctypes.c_uint64))]
        tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        self.addCleanup(tmp.cleanup)
        path = os.path.join(tmp.name, 'rom.bin')

        def build(rom, n):
            with open(path, 'wb') as f:
                f.write(rom)
            out = os.path.join(tmp.name, f'game{n}' + ('.dll' if os.name == 'nt' else '.so'))
            return out, subprocess.run([sys.executable, os.path.join(TOOLS, 'build_rom_code.py'), '--core', 'core_snes', '--rom', path, '--out', out,
                                        '--work', os.path.join(tmp.name, 'build')], capture_output=True, text=True)
        rom = two_banks()
        out, r = build(rom, 1)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        get = ctypes.CDLL(out).recomp_snes_game
        get.restype = ctypes.POINTER(Game)
        game = get(ctypes.c_uint32(1), None).contents
        self.assertEqual((game.abi, game.size, game.crc, game.count, game.instructions[0]), (1, len(rom), zlib.crc32(rom), 2, 0))
        self.assertFalse(get(ctypes.c_uint32(2), None))   # another version's program gets nothing
        with open(out, 'rb') as f:
            self.assertIn(build_rom_code.stamp('core_snes').encode(), f.read())
        out, r = build(b'\0' * 100, 2)
        self.assertEqual(r.returncode, 1)
        self.assertIn('Super Nintendo game', r.stdout)
        self.assertNotIn('Traceback', r.stderr)


if __name__ == '__main__':
    unittest.main()
