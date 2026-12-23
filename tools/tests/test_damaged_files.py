# SPDX-License-Identifier: GPL-3.0-or-later
"""The build's readers on damaged files (all made up here): each must refuse with its own error, or
read what is there, never go on for ever, take memory without a limit or leave the mod's folder.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import json
import os
import random
import struct
import sys
import tempfile
import unittest
import zlib

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
os.environ.setdefault('RECOMP_GAME', 'blackknight')   # (recomp.py reads a recipe as it loads)
import code_mods    # noqa: E402
import dol          # noqa: E402
import new_game     # noqa: E402
import patches      # noqa: E402
import rarc         # noqa: E402
import recomp       # noqa: E402
from test_patches import bps, enc   # noqa: E402


def finish(p, source, target=b''):
    """A BPS/UPS patch's three checksums."""
    p += struct.pack('<II', patches.crc32(source), patches.crc32(target))
    return bytes(p + struct.pack('<I', patches.crc32(bytes(p))))


class Patches(unittest.TestCase):
    SRC = bytes(range(64)) * 4

    def refused(self, name, patch, source=None):
        with self.assertRaises(patches.PatchError):
            patches.apply(name, patch, self.SRC if source is None else source)

    def test_result_size_has_a_limit(self):
        for magic, name in ((b'BPS1', 'a.bps'), (b'UPS1', 'a.ups')):
            p = bytearray(magic) + enc(len(self.SRC)) + enc(1 << 40) + enc(0)
            self.refused(name, finish(p, self.SRC))

    def test_bps_steps_outside(self):
        for action, length, rel in ((2, 4, -9), (3, 4, 5), (0, 1 << 30, 0), (2, 1 << 40, 0)):
            self.refused('a.bps', bps(self.SRC, b'x' * 16, [(action, length, rel)]))

    def test_ips_cut_off_record(self):
        self.refused('a.ips', b'PATCH' + bytes((0, 0, 1, 0, 8)) + b'abcEOF')
        self.refused('a.ips', b'PATCH' + bytes((0, 0, 1, 0, 0, 9)))

    def test_xdelta_window_sizes(self):
        head = b'\xD6\xC3\xC4\x00\x00'
        big = bytes((0x90, 0x80, 0x80, 0x80, 0x00))   # 4 GiB as a VCDIFF number
        self.refused('a.xdelta', head + b'\x00' + b'\x10' + big + b'\x00\x01\x06\x00' + b'x' + b'\x00' + big)
        self.refused('a.xdelta', head + b'\x00' + b'\x10' + b'\x04' + b'\x00\x01\x06\x00' + b'x' + b'\x00' + big)

    def test_random_damage(self):
        rnd = random.Random(1)
        good = {
            'a.bps': bps(self.SRC, self.SRC[:32] + b'hello' + self.SRC[4:8],
                         [(0, 32, 0), (1, 5, b'hello'), (2, 4, 4)]),
            'a.ips': b'PATCH' + bytes((0, 0, 4, 0, 3)) + b'abc' + bytes((0, 0, 9, 0, 0, 0, 9, 7)) + b'EOF',
            'a.xdelta': b'\xD6\xC3\xC4\x00\x00\x01\x20\x00\x10\x0b\x00\x03\x03\x01abc\x04\x13\x08\x05',
        }
        for name, patch in good.items():
            for _ in range(4000):
                b = bytearray(patch)
                for _ in range(rnd.randint(1, 3)):
                    b[rnd.randrange(3, len(b))] = rnd.choice((0, 1, 0x7F, 0x80, 0xFF, rnd.randrange(256)))
                if rnd.random() < 0.3:
                    del b[rnd.randrange(3, len(b)):]
                if name == 'a.bps' and len(b) > 19:   # (with a good checksum, or nothing past it is read)
                    b[-4:] = struct.pack('<I', patches.crc32(bytes(b[:-4])))
                try:
                    self.assertLessEqual(len(patches.apply(name, bytes(b), self.SRC)), patches.MAX_RESULT)
                except patches.PatchError:
                    pass


class Archives(unittest.TestCase):
    def test_compressed_program_unpacks_to_its_size_only(self):
        # (the stream is far bigger than the size stated for it)
        z = zlib.compress(bytes(64 << 20), 9)
        real, asked = zlib.decompressobj, []

        class Spy:
            def __init__(self):
                self.d = real()

            def decompress(self, data, limit=0):
                asked.append(limit)
                return self.d.decompress(data, limit)
        whole = zlib.decompress
        zlib.decompressobj = Spy
        zlib.decompress = lambda *a: self.fail('unpacked without a limit')
        try:
            self.assertIsNone(dol.embedded_dol(struct.pack('>II', len(z), 0x100) + z))
        finally:
            zlib.decompressobj, zlib.decompress = real, whole
        self.assertEqual(asked, [0x101])

    def test_rarc_folder_named_many_times(self):
        # 24 folders, each naming the next one twice: 2^24 visits when each name is followed
        n = 24
        nodes = b''.join(struct.pack('>IIHHI', 0, 0, 0, 2, 2 * i) for i in range(n))
        entries = b''.join(struct.pack('>HHIIII', 0, 0, 0x02000000, i + 1, 0, 0) * 2 for i in range(n))
        names = b'd\0' + bytes(30)
        nodes_off, entries_off = 0x20, 0x20 + len(nodes)
        str_off = entries_off + len(entries)
        head = b'RARC' + struct.pack('>IIIIIII', 0, 0x20, str_off + len(names), 0, 0, 0, 0)
        info = struct.pack('>6I', n, nodes_off, 2 * n, entries_off, len(names), str_off) + bytes(8)
        steps = [0]

        def count(frame, event, arg):
            steps[0] += event == 'call'
            if steps[0] > 100000:
                raise AssertionError('walks the same folders again and again')
        sys.setprofile(count)
        try:
            self.assertEqual(rarc.files(head + info + nodes + entries + names), {})
        finally:
            sys.setprofile(None)


class Names(unittest.TestCase):
    def test_a_name_never_joins_the_next_line(self):
        text = recomp.Generator.func_text('fn_80003100', 'odd name\\', set(), ['\tint a;'])
        self.assertIn('// odd name\nPPC_GEN_FUNC(fn_80003100)', text)

    def test_title_is_one_line(self):
        with tempfile.TemporaryDirectory() as d:
            os.makedirs(os.path.join(d, 'sys'))
            boot = bytearray(0x440)
            boot[:6] = b'GZZE01'
            struct.pack_into('>I', boot, 0x1C, new_game.GC_MAGIC)
            title = b'Two\nLines\r\tHere'
            boot[0x20:0x20 + len(title)] = title
            with open(os.path.join(d, 'sys', 'boot.bin'), 'wb') as fp:
                fp.write(boot)
            self.assertEqual(new_game.read_disc(d)[2], 'Two Lines Here')

    def test_mod_json_stays_inside_the_mod(self):
        for p in ('hooks/a.cpp', 'a..b/c.bps', '.x/y'):
            self.assertTrue(code_mods.inside_mod(p), p)
        for p in ('../a.cpp', 'x/../../a', 'x\\..\\a', '/a', '\\a', 'C:/a', 'C:a', '', None, 7, 'a\0b'):
            self.assertFalse(code_mods.inside_mod(p), p)
        with tempfile.TemporaryDirectory() as d:
            mod = os.path.join(d, 'mod')
            os.makedirs(mod)
            with open(os.path.join(d, 'other.cpp'), 'w') as fp:
                fp.write('//')
            with open(os.path.join(mod, 'mod.json'), 'w') as fp:
                json.dump({'code': {'hooks': ['../other.cpp']}}, fp)
            with self.assertRaises(SystemExit):
                code_mods.CodeMod(mod)


if __name__ == '__main__':
    unittest.main()
