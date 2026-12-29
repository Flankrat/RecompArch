#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/n64 with cartridge files made here: the header in three byte orders, files that aren't cartridges, libdragon's packed
programs, the list of code that had to be interpreted, the C files of a library and the library itself (with a clang at hand).

  python -m unittest discover -s tools/tests -p test_n64_rom.py -v"""
import json
import os
import random
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
TOOLS = os.path.dirname(HERE)
sys.path[:0] = [TOOLS, HERE]
from n64 import homebrew, n64_rom, recompile  # noqa: E402
from words import *  # noqa: E402,F403

ENTRY = 0x80001000


def cartridge(words=(), title=b'MADE HERE', game=b'NTSE', entry=ENTRY, size=0x4000):
    head = struct.pack('>4I', 0x80371240, 0xF, entry, 0).ljust(0x20, b'\0') + title.ljust(20, b' ')
    head = head.ljust(0x3B, b'\0') + game
    return (head.ljust(0x1000, b'\0') + data(words)).ljust(size, b'\0')


def stored(rom, places):
    """The file as a copying device wrote it: byte n of every four comes from places[n]."""
    return b''.join(bytes(rom[i + p] for p in places) for i in range(0, len(rom), 4))


SWAPPED, TURNED = (1, 0, 3, 2), (3, 2, 1, 0)
# start: calls a function and jumps to itself for ever; the function adds one to its argument
PROGRAM = [lui(SP, 0x8020), jal(ENTRY + 24), NOP, beq(0, 0, -1), NOP, NOP, addiu(V0, A0, 1), RETURN, NOP]


class Header(unittest.TestCase):
    def test_three_byte_orders(self):
        rom = cartridge(PROGRAM)
        read = [n64_rom.Rom(f) for f in (rom, stored(rom, SWAPPED), stored(rom, TURNED))]
        self.assertEqual([r.order for r in read], ['big-endian', 'byte-swapped', 'little-endian'])
        for r in read:
            self.assertEqual(r.data, rom)
            self.assertEqual((r.title, r.game_id, r.region, r.pal, r.entry, r.sha1), ('MADE HERE', 'NTSE', 'USA', False, ENTRY, read[0].sha1))

    def test_the_other_three_bytes_say_nothing(self):
        # (homebrew sets the cartridge's speed itself)
        rom = bytearray(cartridge())
        rom[1:4] = b'\x12\x34\x56'
        for places, order in ((None, 'big-endian'), (SWAPPED, 'byte-swapped'), (TURNED, 'little-endian')):
            self.assertEqual(n64_rom.Rom(stored(rom, places) if places else bytes(rom)).order, order)

    def test_other_files(self):
        rom = cartridge()
        for file, why in ((b'', 'too small'), (rom[:0x1000], 'too small'), (bytes(0x4000), 'not a Nintendo 64'), (b'\x80' * 0x4000, 'not a Nintendo 64'),
                          (b'PK\3\4' + bytes(0x4000), 'not a Nintendo 64'), (cartridge(entry=0x1000), 'start address'),
                          (cartridge(entry=ENTRY + 2), 'start address'), (cartridge(size=(64 << 20) + 4), 'larger')):
            with self.assertRaisesRegex(n64_rom.NotARom, why):
                n64_rom.Rom(file)

    def test_names_and_places(self):
        japanese = '\u30c6\u30b9\u30c8'
        self.assertEqual(n64_rom.Rom(cartridge(title=japanese.encode('shift_jis'))).title, japanese)
        self.assertEqual(n64_rom.Rom(cartridge(title=b'\xff\xff\x01')).title, '')
        r = n64_rom.Rom(cartridge(game=b'NTSP'))
        self.assertEqual((r.region, r.pal), ('Europe', True))
        self.assertEqual(n64_rom.Rom(cartridge(game=b'\0\0\0\0')).game_id, '')

    def test_save_memory(self):
        self.assertEqual(n64_rom.Rom(cartridge(game=b'NTSE\x50')).save, 'unknown')
        for last, kind in ((0x00, 'none'), (0x12, 'eeprom4k'), (0x30, 'sram256k'), (0x51, 'flash1m'), (0x60, 'sram1m'), (0x70, 'unknown')):
            self.assertEqual(n64_rom.Rom(cartridge(game=b'NED\0' + bytes([last]))).save, kind)

    def test_command_line(self):
        tool = os.path.join(TOOLS, 'n64', 'n64_rom.py')
        with tempfile.TemporaryDirectory() as tmp:
            game, file = os.path.join(tmp, 'game.v64'), stored(cartridge(), SWAPPED) + b'x'
            with open(game, 'wb') as f:
                f.write(file)
            done = subprocess.run([sys.executable, tool, game, '--json'], capture_output=True, text=True, check=True)
            said = json.loads(done.stdout)
            self.assertEqual((said['byte_order'], said['size']), ('byte-swapped', len(file)))
            with open(game, 'rb') as f:
                self.assertEqual(f.read(), file)
            wrong = subprocess.run([sys.executable, tool, __file__], capture_output=True, text=True)
            self.assertEqual(wrong.returncode, 1)
            self.assertNotIn('Traceback', wrong.stderr)


def packed(plain, r):
    """An LZ4 block, written the simple way: matches wherever a short search finds one, literals for the rest."""
    out, at, waiting = bytearray(), 0, bytearray()

    def number(n):
        while n >= 255:
            out.append(255)
            n -= 255
        out.append(n)

    def piece(length, back):
        out.append(min(len(waiting), 15) << 4 | min(max(length - 4, 0), 15))
        if len(waiting) >= 15:
            number(len(waiting) - 15)
        out.extend(waiting)
        waiting.clear()
        if length:
            out.extend((back & 255, back >> 8))
            if length >= 19:
                number(length - 19)

    while at < len(plain):
        best = (0, 0)
        for back in {1, 2, 4, 8, *(r.randrange(1, 4000) for _ in range(20))}:
            n = 0
            while back <= at and at + n < len(plain) - 5 and plain[at + n] == plain[at + n - back]:
                n += 1
            best = max(best, (n, back))
        if best[0] >= 4:
            piece(*best)
            at += best[0]
        else:
            waiting.append(plain[at])
            at += 1
    piece(0, 0)
    return bytes(out)


def libdragon(segments, entry, wide=False):
    """A cartridge as libdragon makes it: [(address, bytes in the file, memory, flags)]. Packed ones are read to elsewhere first."""
    count, offset = len(segments), 0x200
    rows, body = b'', b''
    for address, held, memory, flags in segments:
        load = address + memory if flags & 0x1000 else address
        values = (offset + len(body), load, address, len(held), memory)
        rows += struct.pack('>II5QQ', 1, flags, *values, 8) if wide else struct.pack('>8I', 1, *values, flags, 8)
        body += held + bytes(-len(held) % 16)
    if wide:
        head = b'\x7fELF\2\2\1'.ljust(16, b'\0') + struct.pack('>HHI3QI6H', 2, 8, 1, entry, 0x40, 0, 0, 0x40, 0x38, count, 0, 0, 0)
    else:
        head = b'\x7fELF\1\2\1'.ljust(16, b'\0') + struct.pack('>HHI3II6H', 2, 8, 1, entry, 0x40, 0, 0, 0x34, 0x20, count, 0, 0, 0)
    elf = (head.ljust(0x40, b'\0') + rows).ljust(offset, b'\0') + body
    rom = bytearray(cartridge(entry=0x80000400, size=0x1F00) + elf)
    rom[0x80:0x80 + len(homebrew.MARK)] = homebrew.MARK
    return bytes(rom) + bytes(-len(rom) % 4)


class Homebrew(unittest.TestCase):
    def test_unpacking(self):
        r = random.Random(64)
        for size in (1, 15, 16, 300, 20000):
            for kinds in (2, 30, 256):
                plain = bytes(r.randrange(kinds) for _ in range(size // 2)) + bytes(size - size // 2)
                block = packed(plain, r)
                self.assertEqual(homebrew.unpack(block, size), plain)
                self.assertEqual(homebrew.unpack(block + b'\0', size), plain)       # (made even for the cartridge)
                if size > 16:
                    self.assertIsNone(homebrew.unpack(block, size - 1))
        self.assertIsNone(homebrew.unpack(b'\x10a\5\0', 100))                       # from before the beginning
        self.assertIsNone(homebrew.unpack(b'\xf0\xff\xff', 100))

    def test_damaged_blocks_end(self):
        r = random.Random(5)
        block = packed(bytes(r.randrange(4) for _ in range(3000)), r)
        for _ in range(300):
            bad = bytearray(block[:r.randrange(len(block))])
            for _ in range(3):
                bad[r.randrange(len(bad) or 1):][:1] = b'\xff'
                if bad:
                    bad[r.randrange(len(bad))] = r.randrange(256)
            got = homebrew.unpack(bytes(bad), 5000)
            self.assertTrue(got is None or len(got) <= 5000)

    def test_programs(self):
        r = random.Random(1)
        code, more = data(PROGRAM), bytes(r.randrange(8) for _ in range(500))
        for wide in (False, True):
            for flags in (5, 0x1005):
                held = [packed(x, r) if flags & 0x1000 else x for x in (code, more)]
                rom = libdragon([(ENTRY, held[0], len(code), flags), (0x80010000, held[1], 0x800, flags)], ENTRY, wide)
                self.assertTrue(homebrew.is_libdragon(rom))
                entry, found = homebrew.program(rom)
                self.assertEqual((entry, [tuple(s) for s in found]), (ENTRY, [(ENTRY, code), (0x80010000, more)]))
                (name, prog), = recompile.programs(n64_rom.Rom(rom))[0]
                self.assertEqual((name, [f.start for f in prog.functions]), ('main', [ENTRY, ENTRY + 24]))

    def test_what_cannot_be_read_is_said(self):
        code = data(PROGRAM)
        good = libdragon([(ENTRY, code, len(code), 5)], ENTRY)
        for rom, why in ((good.replace(b'\x7fELF', b'none'), 'no program'), (good.replace(b'\x7fELF\1\2', b'\x7fELF\1\1'), 'for this console'),
                         (good[:0x1F00 + 0x208], 'cut off'), (good[:0x1F00 + 0x36], 'cut off'),
                         (libdragon([(ENTRY, b'\x10a\5\0', 4096, 0x1005)], ENTRY), 'packed'),
                         (libdragon([(ENTRY, code, len(code), 5)], ENTRY + 0x4000), 'start address'),
                         (libdragon([(0x1000, code, len(code), 5)], 0x1000), 'outside the memory')):
            entry, said = homebrew.program(rom)
            self.assertIsNone(entry)
            self.assertIn(why, said)
        # and such a cartridge still gets a library, an empty one
        with tempfile.TemporaryDirectory() as tmp:
            files, said = recompile.library(good.replace(b'\x7fELF', b'none'), 'game', tmp)
            self.assertEqual(len(files), 1)
            self.assertIn('interpreted', said)


class Library(unittest.TestCase):
    def test_only_changed_files_are_written(self):
        with tempfile.TemporaryDirectory() as tmp:
            files, said = recompile.library(cartridge(PROGRAM), 'game', tmp)
            self.assertIn('2 functions', said)
            before = {f: os.stat(f).st_mtime_ns for f in files}
            for f in files:
                os.utime(f, (1, 1))
            self.assertEqual(recompile.library(cartridge(PROGRAM), 'game', tmp)[0], files)
            self.assertEqual({os.stat(f).st_mtime for f in files}, {1})
            self.assertEqual(len(before), len(files))

    def test_missed_code(self):
        # a second piece, loaded at an address nothing in the file tells: the list says it
        rom = bytearray(cartridge(PROGRAM, size=0x10000))
        piece = data([addiu(V0, A0, 5), sll(V0, V0, 2), addu(V0, V0, A1), RETURN, NOP])
        rom[0x9000:0x9000 + len(piece)] = piece
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, 'missed_code.txt')
            with open(path, 'w') as f:
                f.write('n64 ram 80280000 0 80280000 %08X%08X\n' % (0x9000, len(piece)) * 2)
                f.write('n64 ram 80280000 0\nz80 ram 1 0 1 00\nn64 ram x 0 y zzzzzzzzzzzzzzzz\n\xff\n')
            self.assertEqual(recompile.read_missed(path), [(0x9000, 0x80280000, len(piece))])
            self.assertEqual(recompile.read_missed(path + '-none'), [])
            without, found = (recompile.programs(n64_rom.Rom(bytes(rom)), missed)[0] for missed in ((), recompile.read_missed(path)))
        self.assertEqual([[f.start for f in p.functions] for _, p in without], [[ENTRY, ENTRY + 24]])
        self.assertEqual([[f.start for f in p.functions] for _, p in found], [[ENTRY, ENTRY + 24], [0x80280000]])

    @unittest.skipUnless(os.environ.get('RECOMP_LLVM_DRIVER') or shutil.which('clang') and shutil.which('ld.lld'), 'no clang and lld')
    def test_the_library_is_built(self):
        with tempfile.TemporaryDirectory() as tmp:
            game, out = os.path.join(tmp, 'game.z64'), os.path.join(tmp, 'game.lib')
            for file, code in ((cartridge(PROGRAM), 0), (b'nothing', 1)):
                with open(game, 'wb') as f:
                    f.write(file)
                done = subprocess.run([sys.executable, os.path.join(TOOLS, 'build_rom_code.py'), '--core', 'core_n64', '--rom', game, '--out', out],
                                      capture_output=True, text=True)
                self.assertEqual(done.returncode, code, done.stdout + done.stderr)
            self.assertIn('too small', done.stdout)
            with open(out, 'rb') as f:
                self.assertIn(b'recomp_n64_game', f.read())


if __name__ == '__main__':
    unittest.main()
