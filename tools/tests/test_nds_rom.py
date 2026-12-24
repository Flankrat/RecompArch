# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of tools/nds_rom.py on DS game files made here (made-up bytes and names, no game data).

  python -m unittest discover -s tools/tests -v
"""
import contextlib
import io
import json
import os
import random
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
import nds_rom  # noqa: E402
from nds_rom import NdsError, NdsRom, count_sharing, crc16, shared_places, unpack_backward  # noqa: E402

RAM9, RAM7 = 0x02000000, 0x02380000
MARK = struct.pack('<2I', 0xDEC00621, 0x2106C0DE)


def pattern(n, seed=1):
    """n bytes that don't repeat in a way a mistake could hide in."""
    out, v = bytearray(), seed
    for _ in range(n):
        v = (v * 1103515245 + 12345) & 0x7FFFFFFF
        out.append(v >> 16 & 0xFF)
    return bytes(out)


def pack_backward(data, plain=0):
    """Packs data the way unpack_backward undoes it; the first `plain` bytes stay as they are."""
    rev, out, pos = data[plain:][::-1], bytearray(), 0
    while pos < len(rev):
        flags, group = 0, bytearray()
        for bit in range(7, -1, -1):
            if pos >= len(rev):
                break
            best, dist = 0, 0
            for d in range(3, min(pos, 0x1002) + 1):
                n = 0
                while n < 18 and pos + n < len(rev) and rev[pos + n] == rev[pos + n - d]:
                    n += 1
                if n > best:
                    best, dist = n, d
            if best >= 3:
                flags |= 1 << bit
                pair = best - 3 << 12 | dist - 3
                group += bytes([pair >> 8, pair & 0xFF])
                pos += best
            else:
                group.append(rev[pos])
                pos += 1
        out += bytes([flags]) + group
    body = data[:plain] + bytes(out[::-1])
    pad = -len(body) % 4
    body += b'\xff' * pad
    return body + struct.pack('<2I', 8 + pad << 24 | len(out) + pad + 8, len(data) - len(body) - 8)


class RomMaker:
    """Puts a .nds file together from parts."""

    def __init__(self):
        self.arm9, self.arm7 = pattern(0x900, 9), pattern(0x200, 7)
        self.arm9_at = 0x4000
        self.mark = struct.pack('<2I', 0xE7FFDEFF, 0xE7FFDEFF)
        self.overlays9, self.overlays7 = [], []   # (number, address, size, bss, stored, flags)
        self.files = []                           # contents, numbered after the overlays
        self.names = None                         # makes the file name table from the first number
        self.unit, self.titles, self.header = 0, {}, {}

    def build(self):
        d = bytearray(self.arm9_at)
        d[0:12], d[12:16], d[16:18] = b'MADE UP GAME', b'ZZZE', b'00'
        d[0x12] = self.unit

        def add(data):
            d.extend(b'\xff' * (-len(d) % 0x200))
            at = len(d)
            d.extend(data)
            return at
        arm9 = self.mark + self.arm9[len(self.mark):] if self.arm9_at >= 0x4000 else self.arm9
        struct.pack_into('<4I', d, 0x20, add(arm9), RAM9 + 0x800, RAM9, len(arm9))
        struct.pack_into('<4I', d, 0x30, add(self.arm7), RAM7, RAM7, len(self.arm7))
        fat = []
        for i, overlays in enumerate((self.overlays9, self.overlays7)):
            table = b''
            for number, address, size, bss, stored, flags in overlays:
                at = add(stored)
                table += struct.pack('<8I', number, address, size, bss, address, address + 4, len(fat), flags)
                fat.append((at, at + len(stored)))
            if table:
                struct.pack_into('<2I', d, 0x50 + i * 8, add(table), len(table))
        first = len(fat)
        for content in self.files:
            at = add(content)
            fat.append((at, at + len(content)))
        names = self.names(first) if self.names else struct.pack('<IHH', 8, first, 1) + b'\0'
        struct.pack_into('<2I', d, 0x40, add(names), len(names))
        raw = b''.join(struct.pack('<2I', *f) for f in fat)
        struct.pack_into('<2I', d, 0x48, add(raw), len(raw))
        if self.titles:
            banner = bytearray(0xA40)
            banner[0] = 3
            for i, text in self.titles.items():
                t = text.encode('utf-16-le')
                banner[0x240 + i * 0x100:0x240 + i * 0x100 + len(t)] = t
            struct.pack_into('<I', d, 0x68, add(banner))
        struct.pack_into('<I', d, 0x84, 0x4000)
        for at, value in self.header.items():
            struct.pack_into('<I', d, at, value)
        struct.pack_into('<H', d, 0x15E, crc16(d[:0x15E]))
        return bytes(d)


def with_autoload(blocks, step, packed=False):
    """An ARM9 program whose start-up code copies blocks [(address, data, bss)] elsewhere:
    (as stored, unpacked)."""
    code = bytearray(pattern(0x880, 9) + bytes(0x80))   # (zeros: something the packing can shrink)
    code[0:8] = struct.pack('<2I', 0xE7FFDEFF, 0xE7FFDEFF)   # (what RomMaker puts there anyway)
    start = RAM9 + len(code)
    body = b''.join(b for _, b, _ in blocks)
    entries = b''.join(struct.pack('<3I', a, len(b), z) if step == 3 else struct.pack('<4I', a, len(b), 0x11111111, z)
                       for a, b, z in blocks)
    lst = start + len(body)

    def whole(packed_end):
        code[0x820:0x844] = struct.pack('<7I', lst, lst + len(entries), start, start, start + 0x100, packed_end,
                                        0x5012774) + MARK
        return bytes(code) + body + entries
    if not packed:
        return whole(0), whole(0)
    # (the parameters lie in the part that stays plain, so they don't change the packed size)
    size = len(pack_backward(whole(0), 0x880))
    return pack_backward(whole(RAM9 + size), 0x880), whole(RAM9 + size)


class PackingTest(unittest.TestCase):
    def test_by_hand(self):
        # Read from the end: the note (8 bytes), flags 0x10, then z y x as they are, then "copy
        # 18 from 3 back" (which overlaps itself), then w. A and B lie before the packed part.
        body = b'AB' + b'w' + bytes([0x00, 0xF0]) + b'xyz' + bytes([0x10])
        whole = b'AB' + b'w' + b'xyz' * 7
        packed = body + struct.pack('<2I', 8 << 24 | 7 + 8, len(whole) - len(body) - 8)
        self.assertEqual(unpack_backward(packed), whole)

    def test_there_and_back(self):
        for data in (b'\0' * 1000, pattern(100) * 9, bytes(range(256)) * 5 + pattern(301) + b'abc' * 200):
            for plain in (0, 40):
                packed = pack_backward(data, plain)
                self.assertLess(len(packed), len(data))
                self.assertEqual(unpack_backward(packed), data)

    def test_absurd_size_is_refused_before_reserving_memory(self):
        good = pack_backward(pattern(50) * 20)
        with self.assertRaisesRegex(NdsError, 'end note'):
            unpack_backward(good[:-4] + struct.pack('<I', 0x4000000))

    def test_a_copy_from_far_back(self):
        # Read from the end: 16 plain bytes, 3,784 zeros (210 copies from 3 back, 4 plain bytes), then
        # the 16 bytes once more, 3,800 back
        data = pattern(16, 5) + bytes(3784) + pattern(16, 5)
        items = [data[-1 - k:len(data) - k] for k in range(16)] + [b'\0'] * 4 + [b'\xf0\x00'] * 210 + \
            [struct.pack('>H', 13 << 12 | 3800 - 3)]
        body = b''
        for i in range(0, len(items), 8):
            body += bytes([sum(1 << 7 - k for k, item in enumerate(items[i:i + 8]) if len(item) == 2)]) + b''.join(items[i:i + 8])
        packed = body[::-1] + struct.pack('<2I', 8 << 24 | len(body) + 8, len(data) - len(body) - 8)
        self.assertEqual(unpack_backward(packed), data)

    def test_leftover_packed_bytes(self):
        # Read from the end: flags 0x01, seven bytes as they are, a copy of 18, and that is all of
        # it; but the note counts two more bytes to the packed part
        body = b'\x55\x55' + bytes([0x00, 0xF0]) + b'abcdefg' + bytes([0x01])
        packed = body + struct.pack('<2I', 8 << 24 | len(body) + 8, 25 - len(body) - 8)
        with self.assertRaisesRegex(NdsError, 'longer than what'):
            unpack_backward(packed)

    def test_marked_but_plain(self):
        data = pattern(32) + struct.pack('<2I', 0, 0)
        self.assertEqual(unpack_backward(data), data)

    def test_damaged(self):
        good = pack_backward(pattern(50) * 20)
        extra, = struct.unpack('<I', good[-4:])
        for what, bad in (('no room for a note', b'\1' * 4),
                          ('shorter than its note', good[:-8] + struct.pack('<2I', 0x08000004, 100)),
                          ('longer than the data', good[:-8] + struct.pack('<2I', 0x08FFFFFF, 100)),
                          ('ends too early', good[:-4] + struct.pack('<I', extra + 40)),
                          ('unpacks to more than it says', good[:-4] + struct.pack('<I', extra - 40)),
                          # flags, then a copy from beyond the end
                          ('copies from outside', b'\x05\x00\x80' + struct.pack('<2I', 8 << 24 | 11, 8))):
            with self.assertRaises(NdsError, msg=what):
                unpack_backward(bad)


class RomTest(unittest.TestCase):
    def test_header_and_programs(self):
        m = RomMaker()
        m.titles = {0: 'Tsukuri', 1: 'Made up\nSomebody'}
        rom = NdsRom(m.build())
        self.assertEqual((rom.title, rom.game_code, rom.maker, rom.console), ('MADE UP GAME', 'ZZZE', '00', 'DS'))
        self.assertTrue(rom.header_crc_ok)
        self.assertEqual(rom.secure_area, 'plain')
        self.assertEqual(rom.banner_titles, {'Japanese': 'Tsukuri', 'English': 'Made up\nSomebody'})
        arm9, arm7 = rom.programs()
        self.assertEqual((arm9.cpu, arm9.address, arm9.entry, arm9.data[8:]), (9, RAM9, RAM9 + 0x800, m.arm9[8:]))
        self.assertEqual((arm7.cpu, arm7.address, arm7.entry, arm7.data), (7, RAM7, RAM7, m.arm7))
        self.assertFalse(arm9.packed)
        self.assertEqual([b.kind for b in arm9.blocks()], ['main'])
        self.assertEqual(rom.warnings, [])

    def test_known_checksum(self):
        self.assertEqual(crc16(b'123456789'), 0x4B37)   # (this CRC's published check value)

    def test_autoload_in_both_forms_plain_and_packed(self):
        blocks = [(0x01FF8000, pattern(0x60, 3), 0x20), (0x027E0000, pattern(0x44, 4), 0x100),
                  (0x02F00000, pattern(0x10, 5), 0)]
        for step in (3, 4):
            for packed in (False, True):
                with self.subTest(step=step, packed=packed):
                    m = RomMaker()
                    m.arm9, whole = with_autoload(blocks, step, packed)
                    p = NdsRom(m.build()).programs()[0]
                    self.assertEqual(p.packed, packed)
                    self.assertEqual(p.data, whole)
                    main, *copied = p.blocks()
                    self.assertEqual((main.address, main.data), (RAM9, whole[:0x900]))
                    self.assertEqual([(b.address, b.data, b.bss) for b in copied], blocks)
                    self.assertEqual([b.kind for b in copied], ['itcm', 'autoload', 'autoload'])

    def test_dtcm_above_main_memory(self):
        m = RomMaker()
        m.arm9, _ = with_autoload([(0x01FF8000, pattern(8), 0), (0x0B000000, pattern(8), 4)], 3)
        self.assertEqual([b.kind for b in NdsRom(m.build()).programs()[0].autoload], ['itcm', 'dtcm'])

    def test_autoload_that_does_not_add_up(self):
        m = RomMaker()
        program, _ = with_autoload([(0x01FF8000, pattern(0x40), 0)], 3)
        m.arm9 = program[:-8] + struct.pack('<I', 0x44) + program[-4:]
        with self.assertRaisesRegex(NdsError, 'autoload'):
            NdsRom(m.build()).programs()

    def test_devkitpro_load_list(self):
        # ARM7: header at the entry, then code, the blocks' bytes, the list. ARM9: the same behind its 2 KB, and a stub's
        # (from, to, end) for the start-up code, whose bytes end where the listed ones begin
        blocks = [(0x01FF8000, pattern(0x20, 3), 0x10), (0x0B000000, b'', 0x40), (0x037F8000, pattern(0x60, 4), 0x200)]
        for cpu in (9, 7):
            with self.subTest(cpu=cpu):
                base, at = (RAM9, 0x800) if cpu == 9 else (RAM7, 0)
                crt0 = pattern(0x30, 5) if cpu == 9 else b''
                head, code = 0x28, pattern(0x40, 6)
                start = base + at + head + len(code) + len(crt0)
                lo = start + sum(len(d) for _, d, _ in blocks)
                listed = b''.join(struct.pack('<3I', a, a + len(d), a + len(d) + z) for a, d, z in blocks)
                header = struct.pack('<I4s4I', 0xEA000008, b'MOD%d' % cpu, 0x00280001, start, lo, lo + len(listed)).ljust(head, b'\0')
                if cpu == 9:   # (the stub's words, in the code before the start-up code)
                    code = code[:0x10] + struct.pack('<3I', start - len(crt0), 0x02001000, 0x02001000 + len(crt0)) + code[0x1C:]
                program = bytes(at) + header + code + crt0 + b''.join(d for _, d, _ in blocks) + listed
                m = RomMaker()
                if cpu == 9:
                    m.arm9 = program
                else:
                    m.arm7 = program
                p = NdsRom(m.build()).programs()[0 if cpu == 9 else 1]
                main, *copied = p.blocks()
                self.assertEqual(main.data[8:], program[8:start - len(crt0) - base])   # (RomMaker marks the ARM9's first 8 bytes)
                want = ([(0x02001000, crt0, 0)] if cpu == 9 else []) + blocks
                self.assertEqual([(b.address, b.data, b.bss) for b in copied], want)
                self.assertEqual([b.kind for b in copied], ['autoload', 'itcm', 'dtcm', 'dtcm'] if cpu == 9 else ['autoload'] * 3)
                # a list that doesn't add up, or another mark: nothing is moved
                for bad in (program[:lo - base] + struct.pack('<I', blocks[0][0] + 4) + program[lo - base + 4:],
                            program[:at + 4] + b'MOD8' + program[at + 8:]):
                    if cpu == 9:
                        m.arm9 = bad
                    else:
                        m.arm7 = bad
                    p = NdsRom(m.build()).programs()[0 if cpu == 9 else 1]
                    self.assertEqual(len(p.blocks()), 1)

    def test_overlays(self):
        code = pattern(64, 2) * 12
        packed = pack_backward(code)
        m = RomMaker()
        m.overlays9 = [(0, 0x02100000, len(code), 0x40, packed + b'\xff' * 12, 1 << 24 | len(packed)),
                       (1, 0x02100000, 0x80, 0, pattern(0x80, 6), 0),
                       (2, 0x02100080, 0x40, 0, pattern(0x40, 8), 0),
                       (3, 0x02200000, 0x40, 0, pattern(0x40, 9), 0)]
        m.overlays7 = [(0, 0x02100000, 0x20, 0, pattern(0x20, 10), 0)]
        rom = NdsRom(m.build())
        self.assertEqual([(o.cpu, o.number, o.packed) for o in rom.overlays],
                         [(9, 0, True), (9, 1, False), (9, 2, False), (9, 3, False), (7, 0, False)])
        self.assertEqual(rom.overlays[0].data, code)
        self.assertEqual(rom.overlays[1].data, pattern(0x80, 6))
        block = rom.overlays[0].block()
        self.assertEqual((block.address, block.bss, block.kind, block.overlay), (0x02100000, 0x40, 'overlay', 0))
        # 0 lies over 1 and 2; 1 ends where 2 begins; the other processor's is another matter
        self.assertEqual(shared_places(rom.overlays),
                         {(9, 0): [1, 2], (9, 1): [0], (9, 2): [0], (9, 3): [], (7, 0): []})

    def test_overlay_places_count_zeroed_memory_and_leave_padding_out(self):
        m = RomMaker()
        m.overlays9 = [(0, 0x02100000, 0x20, 0x20, pattern(0x40, 3), 0), (1, 0x02100030, 0x20, 0, pattern(0x20), 0)]
        rom = NdsRom(m.build())
        self.assertEqual(rom.overlays[0].data, pattern(0x40, 3)[:0x20])
        self.assertEqual(shared_places(rom.overlays), {(9, 0): [1], (9, 1): [0]})

    def test_overlays_that_share_one_file(self):
        # 200 entries, all of them for the same 20 KB: a file of about 50 KB that would take 4 MB
        m = RomMaker()
        m.overlays9 = [(k, 0x02100000, 0x20, 0, pattern(0x5000) if k == 0 else b'', 0) for k in range(200)]
        good = m.build()
        self.assertEqual(len(NdsRom(good).overlays), 200)
        at, size = struct.unpack_from('<2I', good, 0x50)
        bad = bytearray(good)
        for k in range(200):
            struct.pack_into('<I', bad, at + k * 32 + 24, 0)
        with self.assertRaisesRegex(NdsError, 'overlay table is damaged'):
            NdsRom(bytes(bad))

    def test_counting_overlays_that_share_a_place(self):
        made = random.Random(65)
        for _ in range(300):
            table = [nds_rom.Overlay(9, k, 0x02100000 + made.randrange(60), made.randrange(1, 12), made.randrange(4), 0, 0, k,
                                     False, b'') for k in range(made.randrange(1, 12))]
            self.assertEqual(count_sharing(table), sum(1 for v in shared_places(table).values() if v))
        self.assertEqual(count_sharing([]), 0)
        # an empty one is in nobody's way
        self.assertEqual(count_sharing([nds_rom.Overlay(9, k, 0x02100000, n, 0, 0, 0, k, False, b'')
                                        for k, n in enumerate((0x40, 0, 0))]), 0)

    def test_overlay_shorter_than_its_entry(self):
        m = RomMaker()
        m.overlays9 = [(5, 0x02100000, 0x100, 0, pattern(0x80), 0)]
        with self.assertRaisesRegex(NdsError, 'overlay 5'):
            NdsRom(m.build()).overlays[0].data

    @staticmethod
    def names(first):
        # a.bin, data/ {b.txt, data/deep/ {c}}
        root = b'\x05a.bin' + b'\x84data' + struct.pack('<H', 0xF001) + b'\0'
        data = b'\x05b.txt' + b'\x84deep' + struct.pack('<H', 0xF002) + b'\0'
        deep = b'\x01c\0'
        return struct.pack('<IHHIHHIHH', 24, first, 3, 24 + len(root), first + 1, 0xF000,
                           24 + len(root) + len(data), first + 2, 0xF001) + root + data + deep

    def test_files(self):
        m = RomMaker()
        m.overlays9 = [(0, 0x02100000, 4, 0, b'code', 0)]
        m.files = [b'first', b'second one', b'']
        m.names = self.names
        rom = NdsRom(m.build())
        self.assertEqual(rom.files, {'a.bin': 1, 'data/b.txt': 2, 'data/deep/c': 3})
        self.assertEqual([rom.file(i) for i in rom.files.values()], [b'first', b'second one', b''])
        with self.assertRaises(NdsError):
            rom.file(4)

    def test_file_names_that_lead_astray(self):
        for entry in (b'\x02..', b'\x04a/bc', b'\x03a\\b', b'\x02c:',
                      b'\x81d' + struct.pack('<H', 0xF000),       # a folder that holds the root
                      b'\x81d' + struct.pack('<H', 0xF009),       # one that doesn't exist
                      b'\x7fshort'):
            m = RomMaker()
            m.names = lambda first: struct.pack('<IHHIHH', 16, first, 2, 16, first, 0xF000) + entry + b'\0'
            rom = NdsRom(m.build())
            with self.assertRaises(NdsError, msg=entry):
                rom.files

    def test_folders_that_share_one_list_of_names(self):
        # 1,000 folders, all with the same 1,000 names: a file of 21 KB, a million names
        names = b''.join(b'\x04' + b'%04d' % k for k in range(1000)) + b'\0'
        root = b''.join(b'\x84' + b'%04d' % k + struct.pack('<H', 0xF000 + k) for k in range(1, 1000)) + b'\0'
        at = 1000 * 8

        def shared(first):
            return struct.pack('<IHH', at + len(names), first, 1000) + \
                struct.pack('<IHH', at, first, 0xF000) * 999 + names + root
        m = RomMaker()
        m.names = shared
        with self.assertRaisesRegex(NdsError, 'name table'):
            NdsRom(m.build()).files

    def test_folders_nested_without_end(self):
        # every folder holds one file and the next folder, all with the longest names there are
        count = 60

        def nested(first):
            table, lists = b'', b''
            for k in range(count):
                table += struct.pack('<IHH', count * 8 + len(lists), first + k, 0xF000 + k - 1 if k else count)
                lists += b'\x7f' + b'f' * 127
                if k + 1 < count:
                    lists += b'\xff' + b'd' * 127 + struct.pack('<H', 0xF001 + k)
                lists += b'\0'
            return table + lists
        m = RomMaker()
        m.names = nested
        with self.assertRaisesRegex(NdsError, 'name table'):
            NdsRom(m.build()).files
        count = 7
        self.assertEqual(len(NdsRom(m.build()).files), 7)

    def test_long_names_in_deep_folders(self):
        # seven folders with the longest names inside each other, 4,000 files in the last: 32 KB of names, 3.6 MB of
        # paths; with files of long names it would be far more than any game has
        def deep(files, length):
            def make(first):
                table, lists, count = b'', b'', 8
                for k in range(count):
                    table += struct.pack('<IHH', count * 8 + len(lists), first, 0xF000 + k - 1 if k else count)
                    lists += b'\xff' + b'd' * 127 + struct.pack('<H', 0xF001 + k) if k + 1 < count else \
                        b''.join(bytes([length]) + b'%0*d' % (length, i) for i in range(files))
                    lists += b'\0'
                return table + lists
            return make
        m = RomMaker()
        m.names = deep(4000, 7)
        self.assertEqual(len(NdsRom(m.build()).files), 4000)
        m.names = deep(20000, 100)
        with self.assertRaisesRegex(NdsError, 'name table'):
            NdsRom(m.build()).files

    def test_more_files_than_numbers(self):
        m = RomMaker()
        m.files = [b''] * 0xF000
        self.assertEqual(len(NdsRom(m.build()).fat), 0xF000)
        m.files += [b'']
        with self.assertRaisesRegex(NdsError, 'more files'):
            NdsRom(m.build())

    def test_a_japanese_title_on_a_western_console(self):
        m = RomMaker()
        m.titles = {1: '\u30b2\u30fc\u30e0'}
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, 'g.nds')
            with open(path, 'wb') as f:
                f.write(m.build())
            r = subprocess.run([sys.executable, nds_rom.__file__, path], capture_output=True, env={**os.environ, 'PYTHONIOENCODING': 'cp1252', 'PYTHONUTF8': '0'})
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn(b'\\u30b2', r.stdout)

    def test_homebrew_with_code_where_the_secure_area_would_be(self):
        # mov, add, ldr, str, cmp, bne, bl, bx lr: as compiled code starts, no mark in front
        words = [0xE3A00000, 0xE2811001, 0xE5932004, 0xE5842008, 0xE3510064, 0x1AFFFFF9, 0xEB000010, 0xE12FFF1E]
        code = b''.join(struct.pack('<I', w + (k // 8 % 16 << 12 if w >> 28 == 14 and w >> 25 & 7 == 1 else 0))
                        for k, w in enumerate(words * 80))
        for size in (0x900, 0x100):      # (a program shorter than a secure area can't have one)
            m = RomMaker()
            m.arm9, m.mark = code[:size] if size < 0x800 else code[:size].ljust(size, b'\0'), b''
            m.header = {0x24: RAM9} if size < 0x800 else {}
            rom = NdsRom(m.build())
            self.assertEqual(rom.secure_area, 'none')
            self.assertEqual(rom.programs()[0].data, m.arm9)

    def test_encrypted_is_refused(self):
        m = RomMaker()
        m.mark = pattern(0x800, 77)
        rom = NdsRom(m.build())
        self.assertEqual(rom.secure_area, 'encrypted')
        m.mark = random.Random(549).randbytes(0x800)   # (the least even one of 3,000)
        self.assertEqual(NdsRom(m.build()).secure_area, 'encrypted')
        with self.assertRaisesRegex(NdsError, "^this game file looks encrypted and can't be used$"):
            rom.programs()

    def test_a_small_unpacker_is_not_called_encrypted(self):
        # code, then data as evenly spread as encrypted bytes are
        code = struct.pack('<8I', 0xE3A00000, 0xE2811001, 0xE5932004, 0xE5842008, 0xE3510064, 0x1AFFFFF9, 0xEB000010, 0xE12FFF1E)
        m = RomMaker()
        for length in (320, 384, 512):
            m.mark = (code * 16)[:length] + random.Random(length).randbytes(0x800 - length)
            self.assertEqual(NdsRom(m.build()).secure_area, 'none', length)
        # with less code the bytes can't tell it from an encrypted one; homebrew's game code does
        m.mark = code + random.Random(1).randbytes(0x800 - len(code))
        self.assertEqual(NdsRom(m.build()).secure_area, 'encrypted')
        for game_code in (b'####', bytes(4)):
            m.header = {0x0C: struct.unpack('<I', game_code)[0]}
            rom = NdsRom(m.build())
            self.assertEqual(rom.secure_area, 'none')
            self.assertEqual(rom.programs()[0].data[:0x800], m.mark)

    def test_the_secure_area_is_only_at_its_place(self):
        m = RomMaker()
        m.mark, m.arm9_at = random.Random(2).randbytes(0x800), 0x8000
        self.assertEqual(NdsRom(m.build()).secure_area, 'none')
        m.arm9_at = 0x7E00
        self.assertEqual(NdsRom(m.build()).secure_area, 'encrypted')

    def test_a_file_that_ends_before_it_starts(self):
        m = RomMaker()
        m.files = [pattern(0x20)]
        bad = bytearray(m.build())
        at, = struct.unpack_from('<I', bad, 0x48)
        struct.pack_into('<2I', bad, at, 0x300, 0x200)
        with self.assertRaisesRegex(NdsError, 'ends before it starts'):
            NdsRom(bytes(bad))

    def test_homebrew_has_no_secure_area(self):
        m = RomMaker()
        m.arm9_at = 0x200
        rom = NdsRom(m.build())
        self.assertEqual(rom.secure_area, 'none')
        self.assertEqual(rom.programs()[0].data, m.arm9)

    def test_dsi_programs(self):
        extra = pattern(0x40, 21)
        m = RomMaker()
        m.unit, m.files = 2, [extra]
        at = NdsRom(m.build()).fat[0][0]
        m.header = {0x1C0: at, 0x1C8: 0x02400000, 0x1CC: 0x40}
        programs = NdsRom(m.build()).programs()
        self.assertEqual([(p.cpu, p.dsi) for p in programs], [(9, False), (7, False), (9, True)])
        self.assertEqual((programs[2].address, programs[2].data, programs[2].entry), (0x02400000, extra, None))
        m.header[0x1C] = 2   # encrypted: left out, the DS programs stay
        rom = NdsRom(m.build())
        self.assertEqual([p.dsi for p in rom.programs()], [False, False])
        rom.programs()
        self.assertEqual(rom.warnings, ['its DSi programs are encrypted and were left out'])

    def test_not_a_game_cut_off_or_odd(self):
        good = RomMaker().build()
        for bad in (b'', b'\0' * 0x4000, pattern(0x8000), good[:0x100]):
            with self.assertRaises(NdsError):
                NdsRom(bad)
        with self.assertRaisesRegex(NdsError, 'cut off'):
            NdsRom(good[:0x4400]).programs()
        changed = bytearray(good)
        changed[0] ^= 1
        rom = NdsRom(bytes(changed))
        self.assertFalse(rom.header_crc_ok)
        self.assertEqual(len(rom.warnings), 1)

    def test_two_blocks_for_one_address(self):
        # (the start-up code copies them one after the other; the second lies over the first)
        blocks = [(0x01FF8000, pattern(0x40, 3), 0), (0x01FF8000, pattern(0x20, 4), 0), (0x01FF8000, pattern(0x10, 5), 8)]
        m = RomMaker()
        m.arm9, _ = with_autoload(blocks, 3)
        m.overlays9 = [(1, 0x02100000, 0x20, 0, pattern(0x20, 6), 0), (1, 0x02100000, 0x20, 0, pattern(0x20, 7), 0)]
        with tempfile.TemporaryDirectory() as d:
            listing = nds_rom.write_code(NdsRom(m.build()), d)
            self.assertEqual(sorted(os.listdir(d)), sorted([p['file'] for p in listing] + ['code.json']))
            itcm = [p for p in listing if p['kind'] == 'itcm']
            self.assertEqual([p['file'] for p in itcm],
                             ['arm9_itcm_01ff8000.bin', 'arm9_itcm_01ff8000_2.bin', 'arm9_itcm_01ff8000_3.bin'])
            for piece, data in zip(itcm + [p for p in listing if p['kind'] == 'overlay'],
                                   [b for _, b, _ in blocks] + [pattern(0x20, 6), pattern(0x20, 7)]):
                with open(os.path.join(d, piece['file']), 'rb') as f:
                    self.assertEqual(f.read(), data)

    def test_command_line(self):
        m = RomMaker()
        m.arm9, whole = with_autoload([(0x01FF8000, pattern(0x40), 8)], 3, True)
        m.overlays9 = [(7, 0x02100000, 0x20, 0, pattern(0x20), 0)]
        with tempfile.TemporaryDirectory() as d:
            path, out = os.path.join(d, 'g.nds'), os.path.join(d, 'code')
            with open(path, 'wb') as f:
                f.write(m.build())
            text = io.StringIO()
            with mock.patch.object(sys, 'argv', ['nds_rom.py', path, '--files', '--code', out]), \
                    contextlib.redirect_stdout(text):
                self.assertEqual(nds_rom.main(), 0)
            self.assertIn('copied to 01ff8000 (itcm): 64 bytes, then 8 zeroed', text.getvalue())
            with open(os.path.join(out, 'code.json'), encoding='utf-8') as f:
                pieces = {p['file']: p for p in json.load(f)['pieces']}
            self.assertEqual(sorted(pieces), ['arm7_main_02380000.bin', 'arm9_itcm_01ff8000.bin',
                                              'arm9_main_02000000.bin', 'arm9_overlay_0007_02100000.bin'])
            self.assertEqual(pieces['arm9_main_02000000.bin']['entry'], '02000800')
            with open(os.path.join(out, 'arm9_main_02000000.bin'), 'rb') as f:
                self.assertEqual(f.read(), whole[:0x900])
            errors = io.StringIO()
            with open(path, 'wb') as f:
                f.write(b'nothing')
            with mock.patch.object(sys, 'argv', ['nds_rom.py', path]), contextlib.redirect_stderr(errors):
                self.assertEqual(nds_rom.main(), 1)
            self.assertIn('too small', errors.getvalue())


class EdgeTest(unittest.TestCase):
    """Edges the hands-on review of PR #65 found untested: each of these fails when its check is taken out."""

    def test_copy_that_would_write_before_the_start(self):
        # three bytes as they are, 18 copied, 18 more, but only 30 in all: there is room for 9
        body = b'\x00\xF0' * 2 + b'xyz' + bytes([0x18])
        with self.assertRaisesRegex(NdsError, 'from or to a place outside'):
            unpack_backward(body + struct.pack('<2I', 8 << 24 | 16, 14))

    def test_copy_cut_off_in_the_middle(self):
        # the copy's second byte would be the last plain one, which isn't packed code
        body = b'\xF0' + b'xyz' + bytes([0x10])
        with self.assertRaisesRegex(NdsError, 'ends too early'):
            unpack_backward(b'PQ' + body + struct.pack('<2I', 8 << 24 | 13, 10))

    def test_the_last_byte_of_the_file(self):
        rom = NdsRom(RomMaker().build())
        end = len(rom.raw)
        self.assertEqual(rom._slice(end - 4, 4, 'it'), rom.raw[-4:])
        with self.assertRaisesRegex(NdsError, 'past the end'):
            rom._slice(end - 4, 5, 'it')

    def test_where_programs_may_lie(self):
        size9, size7 = 0x900, 0x200
        for header, good in (({0x24: RAM9 + size9 - 4}, True), ({0x24: RAM9 + size9}, False), ({0x24: RAM9 - 4}, False),
                             ({0x34: RAM7 + size7 - 4}, True), ({0x34: RAM7 + size7}, False), ({0x34: RAM7 - 4}, False),
                             ({0x28: RAM9 + 2}, False), ({0x38: RAM7 + 2, 0x34: RAM7 + 4}, False),
                             ({0x38: 0x037F8000, 0x34: 0x037F8000}, True), ({0x38: 0x04000000, 0x34: 0x04000000}, False),
                             ({0x28: 0x03000000, 0x24: 0x03000000}, False)):
            m = RomMaker()
            m.header = header
            with self.subTest(header={hex(k): hex(v) for k, v in header.items()}):
                if good:
                    self.assertEqual(len(NdsRom(m.build()).programs()), 2)
                else:
                    with self.assertRaisesRegex(NdsError, 'not a DS game file'):
                        NdsRom(m.build())

    def test_japanese_file_names(self):
        name = '\u30b2\u30fc\u30e0.bin'
        raw = name.encode('shift_jis')
        m = RomMaker()
        m.names = lambda first: struct.pack('<IHH', 8, first, 1) + bytes([len(raw)]) + raw + b'\0'
        self.assertEqual(list(NdsRom(m.build()).files), [name])

    def test_more_folders_than_a_byte_can_count(self):
        count = 300

        def many(first):
            root = b''.join(b'\x84%04d' % k + struct.pack('<H', 0xF000 + k) for k in range(1, count)) + b'\0'
            table = struct.pack('<IHH', count * 8, first, count)
            for k in range(1, count):
                table += struct.pack('<IHH', count * 8 + len(root) + (k - 1) * 3, first + k - 1, 0xF000)
            return table + root + b'\x01f\0' * (count - 1)
        m = RomMaker()
        m.names = many
        files = NdsRom(m.build()).files
        self.assertEqual(files, {f'{k:04d}/f': k - 1 for k in range(1, count)})

    def test_a_folder_reached_twice(self):
        m = RomMaker()
        m.names = lambda first: struct.pack('<IHHIHH', 16, first, 2, 24, first, 0xF000) + \
            b'\x81a\x01\xF0' + b'\x81b' + b'\x01\xF0' + b'\0'
        with self.assertRaisesRegex(NdsError, 'name table'):
            NdsRom(m.build()).files
        m.names = lambda first: struct.pack('<IHHIHH', 16, first, 2, 20, first, 0xF000) + b'\x81a\x01\xF0' + b'\0'
        self.assertEqual(NdsRom(m.build()).files, {})

    def test_other_flags_of_an_overlay(self):
        code = pattern(64, 2) * 4
        packed = pack_backward(code)
        m = RomMaker()
        m.overlays9 = [(0, 0x02100000, len(packed), 0, packed, 2 << 24 | len(packed)),       # (2: signed, not packed)
                       (1, 0x02100000, len(code), 0, packed, 3 << 24 | len(packed))]
        overlays = NdsRom(m.build()).overlays
        self.assertEqual([o.packed for o in overlays], [False, True])
        self.assertEqual([o.data for o in overlays], [packed, code])

    def test_a_ds_game_has_no_dsi_programs(self):
        m = RomMaker()
        m.files = [pattern(0x40)]
        at = NdsRom(m.build()).fat[0][0]
        m.header = {0x1C0: at, 0x1C8: 0x02400000, 0x1CC: 0x40}   # (a plain DS game may have anything there)
        self.assertEqual(len(NdsRom(m.build()).programs()), 2)

    def test_where_the_packing_ends(self):
        stored, whole = with_autoload([(0x01FF8000, pattern(0x40), 0)], 3, True)
        m = RomMaker()
        m.arm9 = stored + pattern(12)   # (bytes behind the packed part don't belong to it)
        self.assertEqual(NdsRom(m.build()).programs()[0].data, whole)
        for end in (len(stored) + 4, 4):
            m.arm9 = stored[:0x834] + struct.pack('<I', RAM9 + end) + stored[0x838:]
            with self.assertRaisesRegex(NdsError, 'outside itself'):
                NdsRom(m.build()).programs()

    def test_an_autoload_list_outside_the_program(self):
        program, _ = with_autoload([(0x01FF8000, pattern(0x40), 0)], 3)
        m = RomMaker()
        m.arm9 = program[:0x824] + struct.pack('<I', RAM9 + len(program) + 12) + program[0x828:]
        with self.assertRaisesRegex(NdsError, 'lies outside it'):
            NdsRom(m.build()).programs()

    def test_a_title_that_is_cut_off(self):
        m = RomMaker()
        m.titles = {1: 'Made up'}
        good = m.build()
        at, = struct.unpack_from('<I', good, 0x68)
        self.assertEqual(NdsRom(good[:at + 0x840]).banner_titles, {'English': 'Made up'})
        self.assertEqual(NdsRom(good[:at + 0x83F]).banner_titles, {})


if __name__ == '__main__':
    unittest.main()
