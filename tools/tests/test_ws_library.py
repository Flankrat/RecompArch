# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/ws/recompile.py with made-up WonderSwan programs: which files are cartridges, the code that is found through the
cartridge's windows, the list of missed code, the C files of a game's library, and (once tools/build_rom_code.py takes
tools/library_cores, with clang and lld) the library itself.

  python -m unittest discover -s tools/tests -p test_ws_library.py -v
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
from v30mz import emit_blocks, flow  # noqa: E402
from ws import recompile  # noqa: E402

INC, RETF, HLT = b'\x40', b'\xCB', b'\xF4'


def far(op, segment, offset):   # CALL far 9A, JMP far EA
    return bytes([op]) + offset.to_bytes(2, 'little') + segment.to_bytes(2, 'little')


def cartridge(parts, size=0x20000, segment=0xF000):
    """A cartridge with bytes at these places, FF elsewhere; it starts at segment:0000."""
    rom = bytearray(b'\xFF' * size)
    for at, data in ((size - 16, far(0xEA, segment, 0) + bytes(11)), *parts.items()):
        rom[at:at + len(data)] = data
    return bytes(rom)


def line(place, ip):
    """As runtime/retro_mesen/ws_family.cpp (Missed) and runtime/retro/retro_code.c write it"""
    return 'v30mz rom %x %x\n' % (place | ip >> 12 << 24, ip >> 4 & 0xFF)


class CartridgeTest(unittest.TestCase):
    def test_what_is_one(self):
        rom = cartridge({})
        self.assertTrue(recompile.is_cartridge(rom))
        inside = rom[:-15] + far(0xEA, 0x0FFF, 0x10)[1:] + rom[-11:]    # 0FFF:0010 = 10000
        self.assertTrue(recompile.is_cartridge(inside))
        for bad in (b'', b'\xEA' * 16, rom + b'\0', rom[:0xC000], bytes(0x10000), b'\xFF' * 0x10000, rom[:-16] + b'\x90' + rom[-15:],
                    rom[:-12] + b'\0' + rom[-11:], b'\xEA' * ((1 << 24) + 0x10000)):
            self.assertFalse(recompile.is_cartridge(bad), len(bad))
        with self.assertRaisesRegex(ValueError, "isn't a WonderSwan game file"):
            recompile.library(b'no', 'game', '.')

    def test_as_the_program_judges(self):
        """runtime/retro_mesen/ws_cartridge.h has the same rule: the same numbers stand in it"""
        with open(os.path.join(TOOLS, '..', 'runtime', 'retro_mesen', 'ws_cartridge.h'), encoding='utf-8') as f:
            text = f.read()
        self.assertIn('size < 0x10000 || size > 0x1000000 || size % 0x10000', text)
        self.assertIn('end[0] == 0xEA', text)
        self.assertIn('>= 0x1000;', text)

    def test_windows(self):
        """Where MesenCE's WsCart::RefreshMappings puts the banks"""
        cart = recompile.Cartridge(cartridge({}, 0x200000))
        self.assertEqual(cart.top, 1)
        self.assertEqual(cart.place(('linear', 1), 0x40000), 0x140000)
        self.assertEqual(cart.place(('linear', 0), 0xFFFFF), 0x0FFFFF)
        self.assertIsNone(cart.place(('linear', 1), 0x3FFFF))
        self.assertEqual(cart.place(('bank', 0x12), 0x2ABCD), 0x12ABCD)
        self.assertIsNone(cart.place(('bank', 0x12), 0x30000))
        small = recompile.Cartridge(cartridge({}, 0x20000))
        self.assertEqual(small.place(('linear', 0), 0xF1234), 0x11234)
        self.assertEqual(small.place(('linear', 0), 0xC1234), 0x01234)
        odd = recompile.Cartridge(cartridge({0: INC}, 0x30000))   # 192 KB: filled up at its beginning
        self.assertEqual((odd.size, odd.data[0x10000], odd.data[-16]), (0x40000, INC[0], 0xEA))

    def test_every_place_has_an_entry_that_leads_there(self):
        for size in (0x10000, 0x20000, 0x80000, 0x100000, 0x200000, 0x400000):
            cart = recompile.Cartridge(cartridge({}, size))
            for place in (0, 0x1230, size // 2 + 0x4560, size - 0x7890, size - 16):
                for ip in (place & 0xFFFF, place & 15, 0x8000 | place & 0xFFF):
                    window, (segment, offset) = cart.entry(place, ip)
                    self.assertEqual((cart.place(window, (segment << 4) + offset), offset), (place, ip))
            self.assertIsNone(cart.entry(size, 0))
            self.assertIsNone(cart.entry(0x123, 0x124))   # (no segment begins there)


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

    def listed(self, *lines):
        with open(self.missed, 'w', encoding='utf-8') as f:
            f.writelines(lines)
        return self.missed

    def places(self, texts):
        """The table's rows: (place, offset)"""
        return [(int(a, 16), int(ip, 16)) for a, ip in re.findall(r'^    \{0x([0-9A-F]+)u, 0x([0-9A-F]+)u, \w+, ', texts['game_index.c'], re.M)]

    def test_from_the_start(self):
        rom = cartridge({0x10000: INC + far(0x9A, 0xE000, 0x100) + HLT, 0x0100: INC + RETF})
        texts, found = self.make(rom)
        places = self.places(texts)
        self.assertEqual(places, [(0x100, 0x100), (0x10000, 0), (0x10006, 6), (0x1FFF0, 0)])
        self.assertEqual(sorted(texts), ['game_000.c', 'game_004.c', 'game_007.c', 'game_index.c'])
        self.assertIn('128 KB: ', found)
        self.assertIn('WS_LIBRARY_ABI, %d, 0x%08Xu, %d, s_blocks' % (len(rom), zlib.crc32(rom), len(places)), texts['game_index.c'])
        for fn in re.findall(r'HIDDEN void (\w+)\(V30\* c\);', texts['game_index.c']):   # each function once, in one file
            self.assertEqual(sum(t.count('HIDDEN void %s(V30* c)\n{' % fn) for n, t in texts.items()), 1)

    def test_empty_cartridge_is_no_code(self):
        texts, _ = self.make(cartridge({0x10000: far(0x9A, 0xE000, 0x100) + far(0xEA, 0xE000, 0)}))   # both lead into FF
        self.assertEqual(self.places(texts), [(0x10000, 0), (0x10005, 5), (0x1FFF0, 0)])

    def test_behind_a_port_write_the_code_can_be_entered(self):
        """WsCpu::Out ends the stretch of recompiled code; without this the interpreter would go on"""
        rom = cartridge({0x10000: b'\xE6\x07' + INC + b'\xEF' + INC + b'\xF3\x6E' + INC + b'\xE4\x07' + INC + HLT})
        self.assertEqual([ip for place, ip in self.places(self.make(rom)[0]) if place >> 16 == 1 and ip < 16 and place < 0x1FFF0], [0, 2, 4, 7])

    def test_a_bank_that_was_missed(self):
        """Code in the first megabyte of two, seen through the window at 20000; what it calls lies in the last megabyte"""
        rom = cartridge({0x1F0000: HLT, 0x012340: INC + far(0x9A, 0xE000, 0x10) + RETF, 0x1E0010: INC + RETF, 0x052000: INC + RETF}, 0x200000)
        self.assertEqual(self.places(self.make(rom)[0]), [(0x1F0000, 0), (0x1FFFF0, 0)])
        texts, _ = self.make(rom, self.listed(line(0x012340, 0x2340), line(0x052000, 0x2000)))
        self.assertEqual(self.places(texts), [(0x012340, 0x2340), (0x012346, 0x2346), (0x052000, 0x2000), (0x1E0010, 0x10), (0x1F0000, 0), (0x1FFFF0, 0)])

    def test_the_same_place_under_two_offsets(self):
        rom = cartridge({0x10000: HLT, 0x00100: INC + RETF})
        texts, _ = self.make(rom, self.listed(line(0x100, 0x100), line(0x100, 0x20), line(0x100, 0x100)))
        self.assertEqual([p for p in self.places(texts) if p[0] < 0x10000], [(0x100, 0x20), (0x100, 0x100)])

    def test_lines_nobody_can_read(self):
        rom = cartridge({0x10000: HLT, 0x00100: INC + RETF})
        plain = self.places(self.make(rom)[0])
        with open(self.missed, 'wb') as f:
            f.write(b'v30mz rom x 0\nv30mz rom 100\nz80 rom 100 10\nv30mz ram 100 10\nv30mz rom 100 100\nv30mz rom -1 0\nv30mz rom fffffffff 0\n'
                    b'v30mz rom 20100 10\n\xff\xfe\x00 rom 100 10\n')
        self.assertEqual(self.places(self.make(rom, self.missed)[0]), plain)
        self.assertEqual(recompile.read_list(os.path.join(self.dir, 'none.txt')), [])

    def test_the_same_code_as_in_the_program(self):
        """Nothing but the frame differs from emit_blocks.emit_code, whose code recomparch_v30mz_test compares with the interpreter"""
        rom = cartridge({0x10000: INC + b'\xEB\xFD'})
        whole, _ = emit_blocks.emit_code(recompile.Cartridge(rom).reader(('linear', 0)), [(0xFFFF, 0)], 'l0')
        texts, _ = self.make(rom)
        own = ''.join(t[len(recompile.HEAD):] for n, t in sorted(texts.items()) if n != 'game_index.c')
        self.assertEqual(own.replace('HIDDEN void', 'static void').split(), whole[:whole.index('static const V30Block')].split())

    def test_files_that_stay_the_same_are_left_alone(self):
        rom = cartridge({0x10000: HLT, 0x00100: INC + RETF})
        self.make(rom)
        path = os.path.join(self.dir, 'gen', 'game_004.c')
        os.utime(path, (1, 1))
        self.make(rom, self.listed(line(0x100, 0x100)))
        self.assertEqual(os.stat(path).st_mtime, 1)

    def test_functions(self):
        """emit_blocks.functions: what emit_code writes, one by one"""
        read = recompile.Cartridge(cartridge({0x10000: INC + HLT})).reader(('linear', 0))
        found = list(emit_blocks.functions('f', flow.find_code(read, [(0xF000, 0)])))
        self.assertEqual([(name, rows) for name, _, rows in found], [('f_F000_0000', [(0xF0000, 0, 'f_F000_0000', 0xF0000, 2, zlib.crc32(INC + HLT))])])


def have_tools():
    try:
        llvm = build_game_dll.find_llvm(None)
    except SystemExit:
        return False
    linker = 'lld-link' if os.name == 'nt' else 'ld.lld'
    return all(os.path.exists(build_game_dll.tool(llvm, t)[1]) for t in ('clang', linker))


@unittest.skipUnless('core_ws' in build_rom_code.CORES, 'tools/build_rom_code.py does not look into tools/library_cores yet')
@unittest.skipUnless(have_tools(), 'no clang and lld here')
class BuildTest(unittest.TestCase):
    def test_a_library(self):
        class Game(ctypes.Structure):   # (runtime/retro_mesen/ws_library.h WsGame)
            _fields_ = [(n, ctypes.c_uint32) for n in ('abi', 'size', 'crc', 'count')] + [('blocks', ctypes.c_void_p)]
        tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        self.addCleanup(tmp.cleanup)
        path = os.path.join(tmp.name, 'rom.bin')

        def build(rom, n):
            with open(path, 'wb') as f:
                f.write(rom)
            out = os.path.join(tmp.name, f'game{n}' + ('.dll' if os.name == 'nt' else '.so'))
            return out, subprocess.run([sys.executable, os.path.join(TOOLS, 'build_rom_code.py'), '--core', 'core_ws', '--rom', path, '--out', out,
                                        '--work', os.path.join(tmp.name, 'build')], capture_output=True, text=True)
        rom = cartridge({0x10000: INC + far(0x9A, 0xE000, 0x100) + HLT, 0x0100: INC + RETF})
        out, r = build(rom, 1)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        get = ctypes.CDLL(out).recomp_ws_game
        get.restype = ctypes.POINTER(Game)
        game = get(ctypes.c_uint32(1)).contents
        self.assertEqual((game.abi, game.size, game.crc, game.count), (1, len(rom), zlib.crc32(rom), 4))
        self.assertFalse(get(ctypes.c_uint32(2)))   # another version's program gets nothing
        with open(out, 'rb') as f:
            self.assertIn(build_rom_code.stamp('core_ws').encode(), f.read())
        out, r = build(b'\0' * 100, 2)
        self.assertEqual(r.returncode, 1)
        self.assertIn('WonderSwan game', r.stdout)
        self.assertNotIn('Traceback', r.stderr)


if __name__ == '__main__':
    unittest.main()
