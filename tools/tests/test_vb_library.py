# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/vb/recompile.py with made-up Virtual Boy programs: which files are cartridges, the code that is found, the list of
missed code, the C files of a game's library, and (once tools/build_rom_code.py knows core_vb, with clang and lld) the library itself.

  python -m unittest discover -s tools/tests -p test_vb_library.py -v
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
import build_game_dll  # noqa: E402
import build_rom_code  # noqa: E402
from v810 import emit_blocks, flow  # noqa: E402
from vb import recompile  # noqa: E402

RET = bytes([0x1F, 0x18])            # JMP [r31]
START = 0x07000000


def movhi(value, a, b):
    return (0x2F << 26 | b << 21 | a << 16 | value).to_bytes(4, 'big')[1::-1] + value.to_bytes(2, 'little')


def movea(value, a, b):
    return (0x28 << 10 | b << 5 | a).to_bytes(2, 'little') + (value & 0xFFFF).to_bytes(2, 'little')


def address(value, reg):
    """The two instructions a compiler makes an address with"""
    return movhi((value + 0x8000) >> 16 & 0xFFFF, 0, reg) + movea(value, reg, reg)


def cartridge(parts, size=0x10000):
    """A cartridge with bytes at these places, FF elsewhere; it starts at 07000000."""
    rom = bytearray(b'\xFF' * size)
    for at, data in ((size - 16, movhi(0x700, 0, 10) + bytes([0x0A, 0x18])), *parts.items()):   # MOVHI, JMP [r10]
        rom[at:at + len(data)] = data
    return bytes(rom)


ADD = bytes([0x41, 0x45])            # ADD 1, r10


def methods():
    """Three routines nothing jumps to: 0x4010's address is put together by the code, 0x4020's stands in a table, 0x8010's nowhere."""
    return cartridge({0: address(START + 0x4010, 11) + address(START + 0x5000, 12) + b'\x00\x8A',
                      0x4000: ADD + RET + bytes(12) + ADD + RET, 0x401E: RET + ADD + ADD + RET, 0x400E: RET,
                      0x5000: (START + 0x4020).to_bytes(4, 'little') + (START + 0x5000).to_bytes(4, 'little') + (START + 0x4022).to_bytes(4, 'little'),
                      0x800E: RET + ADD + RET})


class CartridgeTest(unittest.TestCase):
    def test_what_is_one(self):
        rom = cartridge({})
        self.assertTrue(recompile.is_cartridge(rom))
        for bad in (b'', b'\x18' * 512, rom + b'\0', rom[:0xC000], bytes(0x8000), b'\xFF' * 0x8000, b'\x18' * (1 << 25),
                    (b'Private Sub Form_Load()\r\nEnd Sub\r\n' * 200)[:4096], rom[:-12] + b'\xFF' * 12):
            self.assertFalse(recompile.is_cartridge(bad), bad[:20])
        with self.assertRaisesRegex(ValueError, "doesn't look like a Virtual Boy game"):
            recompile.library(b'no', 'game', '.')

    def test_as_the_program_judges(self):
        """runtime/retro_vb/vb_cartridge.h has the same rule: the same numbers stand in it"""
        with open(os.path.join(TOOLS, '..', 'runtime', 'retro_vb', 'vb_cartridge.h'), encoding='utf-8') as f:
            text = f.read()
        self.assertIn('kSmallestCartridge = 1024, kLargestCartridge = size_t(1) << 24', text)
        self.assertEqual(re.findall(r'op == (0x[0-9A-F]+)', text), ['0x06', '0x2A', '0x2B', '0x1B', '0x32', '0x36', '0x18', '0x19', '0x1A'])


class LibraryTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        self.addCleanup(tmp.cleanup)
        self.dir = tmp.name
        self.missed = os.path.join(self.dir, 'missed_code.txt')

    def make(self, rom, missed=None):
        files, found = recompile.library(rom, 'game', os.path.join(self.dir, 'gen'), missed)
        out = {}
        for f in files:
            with open(f, encoding='utf-8') as g:
                out[os.path.basename(f)] = g.read()
        return out, found

    def places(self, texts):
        """The table's rows: place -> function"""
        return {int(a, 16): fn for a, fn in re.findall(r'^    \{0x([0-9A-F]+)u, (f_\w+), ', texts['game_index.c'], re.M)}

    def test_functions_known_by_their_address(self):
        texts, _ = self.make(methods())
        places = self.places(texts)
        self.assertIn(START + 0x4010, places)        # MOVHI and MOVEA made it
        self.assertIn(START + 0x4020, places)        # it stands in the cartridge
        self.assertNotIn(START + 0x4022, places)     # so does this, but no function begins there
        self.assertNotIn(START + 0x5000, places)     # and this is the table itself
        self.assertNotIn(START + 0x8010, places)     # nobody names it

    def test_files_and_table(self):
        rom = methods()
        texts, found = self.make(rom)
        self.assertEqual(sorted(texts), ['game_01C00.c', 'game_01C01.c', 'game_3FFFF.c', 'game_index.c'])
        self.assertIn('64 KB: ', found)
        for place, fn in self.places(texts).items():      # every function is in the file of its place, and declared once in the index
            self.assertIn('HIDDEN void %s(V810* c)\n{' % fn, texts['game_%05X.c' % (int(fn[2:], 16) >> 14)])
            self.assertEqual(texts['game_index.c'].count('HIDDEN void %s(V810* c);' % fn), 1)
        rows = list(self.places(texts))
        self.assertEqual(rows, sorted(rows))              # (vb::SetCode looks places up by halves)
        self.assertIn('VB_LIBRARY_ABI, %d, 0x%08Xu, %d, s_blocks' % (len(rom), zlib.crc32(rom), len(rows)), texts['game_index.c'])

    def test_the_same_code_as_in_the_program(self):
        """Nothing but the frame differs from emit_blocks.emit_code, whose code recomparch_v810_test compares with the interpreter"""
        rom = cartridge({0: ADD + bytes([0xFE, 0x8B])})
        entries = [START, *recompile.VECTORS, recompile.START]
        whole, code = emit_blocks.emit_code(recompile.reader(rom), entries[1:], 'f')
        texts, _ = self.make(rom)
        own = ''.join(t[len(recompile.HEAD):] for n, t in sorted(texts.items()) if n != 'game_index.c')
        self.assertEqual(own.replace('HIDDEN void', 'static void').split(), whole[:whole.index('static const V810Block')].split())
        self.assertIn(START, code.insns)

    def test_empty_memory_is_no_code(self):
        """The fault vectors of a cartridge that has none are FF: the finder doesn't run through them into the start, 16 bytes
        before the end, where it would miss what register the jump goes by"""
        places = self.places(self.make(cartridge({0: b'\x00\x8A'}))[0])
        self.assertEqual(set(places), {START, 0xFFFFFFF0})

    def test_missed_places(self):
        rom = methods()
        with open(self.missed, 'w', encoding='utf-8') as f:
            f.write('v810 rom 7008010 0\nv810 rom 7008010 0\n')
        self.assertIn(START + 0x8010, self.places(self.make(rom, self.missed)[0]))
        plain = self.places(self.make(rom)[0])
        # lines nobody can read, another processor's, an address without a program: left out
        with open(self.missed, 'wb') as f:
            f.write(b'v810 rom x 0\nv810 rom 7008010\nz80 rom 7008010 0\nv810 ram 7008010 0\nv810 rom 5008010 0\nv810 rom 7008011 0\n'
                    b'v810 rom -1 0\nv810 rom ffffffffff 0\n\xff\xfe\x00 rom 7008010 0\n')
        self.assertEqual(self.places(self.make(rom, self.missed)[0]), plain)
        self.assertEqual(recompile.read_list(os.path.join(self.dir, 'none.txt')), [])

    def test_files_that_stay_the_same_are_left_alone(self):
        rom = methods()
        self.make(rom)
        path = os.path.join(self.dir, 'gen', 'game_01C00.c')
        os.utime(path, (1, 1))
        with open(self.missed, 'w', encoding='utf-8') as f:
            f.write('v810 rom 7008010 0\n')
        self.make(rom, self.missed)
        self.assertEqual(os.stat(path).st_mtime, 1)


def have_tools():
    try:
        llvm = build_game_dll.find_llvm(None)
    except SystemExit:
        return False
    linker = 'lld-link' if os.name == 'nt' else 'ld.lld'
    return all(os.path.exists(build_game_dll.tool(llvm, t)[1]) for t in ('clang', linker))


@unittest.skipUnless('core_vb' in build_rom_code.CORES, 'tools/build_rom_code.py has no core_vb yet')
@unittest.skipUnless(have_tools(), 'no clang and lld here')
class BuildTest(unittest.TestCase):
    def test_a_library(self):
        class Game(ctypes.Structure):   # (runtime/retro_vb/vb_library.h VbGame)
            _fields_ = [(n, ctypes.c_uint32) for n in ('abi', 'size', 'crc', 'count')] + [('blocks', ctypes.c_void_p)]
        tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        self.addCleanup(tmp.cleanup)
        path = os.path.join(tmp.name, 'rom.bin')

        def build(rom, n):
            with open(path, 'wb') as f:
                f.write(rom)
            out = os.path.join(tmp.name, f'game{n}' + ('.dll' if os.name == 'nt' else '.so'))
            return out, subprocess.run([sys.executable, os.path.join(TOOLS, 'build_rom_code.py'), '--core', 'core_vb', '--rom', path, '--out', out,
                                        '--work', os.path.join(tmp.name, 'build')], capture_output=True, text=True)
        rom = methods()
        out, r = build(rom, 1)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        get = ctypes.CDLL(out).recomp_vb_game
        get.restype = ctypes.POINTER(Game)
        game = get(ctypes.c_uint32(1)).contents
        self.assertEqual((game.abi, game.size, game.crc), (1, len(rom), zlib.crc32(rom)))
        self.assertGreater(game.count, 3)
        self.assertFalse(get(ctypes.c_uint32(2)))   # another version's program gets nothing
        with open(out, 'rb') as f:
            self.assertIn(build_rom_code.stamp('core_vb').encode(), f.read())
        out, r = build(b'\0' * 100, 2)
        self.assertEqual(r.returncode, 1)
        self.assertIn('Virtual Boy game', r.stdout)
        self.assertNotIn('Traceback', r.stderr)


if __name__ == '__main__':
    unittest.main()
