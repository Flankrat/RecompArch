# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of tools/saturn_sh2.py that need no console: which code is found, where compiled code can be entered, what is left
to the interpreter, and that the C++ it writes compiles. What the code does is compared with the interpreter by
tools/saturn_test/compare_sh2.py, which needs the built machine test.

  python -m unittest discover -s tools/tests -v
"""
import os
import struct
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [os.path.join(HERE, '..'), os.path.join(HERE, '..', 'saturn_test'), HERE]
import cxx_compiler  # noqa: E402
import random_sh2  # noqa: E402
import saturn_sh2 as S  # noqa: E402
import writes_sh2  # noqa: E402

BASE = 0x06004000


def words(*values):
    return b''.join(struct.pack('>H', v) for v in values)


def pieces(code):
    image = S.read_program(code)
    return S.pieces(image, S.find(image))


class ReadTest(unittest.TestCase):
    def test_plain_code(self):
        image = S.read_program(words(0x000B, 0x0009))
        self.assertEqual((image.entries, image.read(BASE, 4), image.read(BASE + 4, 2)), ([BASE], 0x000B0009, None))

    def test_the_first_program_of_a_disc(self):
        def record(name, sector, size, folder=False):
            r = bytearray((34 + len(name)) & ~1)
            r[0] = len(r)
            r[2:6], r[10:14] = struct.pack('<I', sector), struct.pack('<I', size)
            r[25], r[32] = 2 * folder, len(name)
            r[33:33 + len(name)] = name
            return bytes(r)
        code = words(0x000B, 0x0009)
        disc = bytearray(24 * 2048)
        disc[0:16] = b'SEGA SEGASATURN '
        disc[0xF0:0xF4] = struct.pack('>I', 0x06010000)
        disc[16 * 2048:16 * 2048 + 7] = b'\1CD001\1'
        disc[16 * 2048 + 156:16 * 2048 + 190] = record(b'\0', 20, 2048, True)
        listing = record(b'\0', 20, 2048, True) + record(b'\1', 20, 2048, True) + record(b'ZZ;1', 21, len(code)) + record(b'A;1', 22, 9)
        disc[20 * 2048:20 * 2048 + len(listing)] = listing
        disc[21 * 2048:21 * 2048 + len(code)] = code
        with tempfile.TemporaryDirectory() as folder:
            path = os.path.join(folder, 'disc.iso')
            with open(path, 'wb') as f:
                f.write(disc)
            image = S.read_disc(path)
            self.assertEqual((image.entries, image.read(0x06010000, 4), image.read(0x06010004, 2)), ([0x06010000], 0x000B0009, None))
            with open(path, 'wb') as f:
                f.write(b'X' + disc[1:])
            with self.assertRaisesRegex(ValueError, 'not a Saturn disc'):
                S.read_disc(path)

    def test_another_consoles_elf(self):
        elf = bytearray(52)
        elf[:6] = b'\x7fELF\x01\x01'
        with self.assertRaises(ValueError):
            S.read_program(bytes(elf))

    def test_cut_off_elf(self):
        elf = bytearray(52)
        elf[:6], elf[18:20] = b'\x7fELF\x01\x02', b'\x00\x2A'
        for table, size, count in ((52, 32, 1), (0xFFFFFFF0, 32, 1), (0, 8, 1)):
            elf[28:32], elf[42:46] = struct.pack('>I', table), struct.pack('>HH', size, count)
            with self.assertRaises(ValueError):
                S.read_program(bytes(elf))


class PieceTest(unittest.TestCase):
    def test_loop_with_delay_slot(self):
        # mov #5,r0 ; dt r0 ; bf/s back to dt ; add #1,r1 ; rts ; nop
        (p,) = pieces(words(0xE005, 0x4010, 0x8FFD, 0x7101, 0x000B, 0x0009))
        self.assertEqual(p.start, BASE)
        self.assertIn(BASE + 2, p.entries)          # the loop's top can be entered
        self.assertEqual(p.given, set())
        self.assertEqual(p.words, 6)

    def test_left_to_the_interpreter(self):
        # mov #1,r0 ; tas.b @r1 ; trapa #32 ; rts ; nop
        (p,) = pieces(words(0xE001, 0x411B, 0xC320, 0x000B, 0x0009))
        self.assertIn(BASE + 2, p.given)
        self.assertNotIn(BASE + 2, p.entries)
        self.assertNotIn(BASE + 4, p.order)         # what comes after it is entered from outside

    def test_changed_word_is_watched(self):
        (p,) = pieces(words(0xE005, 0x000B, 0x0009, 0x1234, 0x5678))
        self.assertIn(BASE + 4, p.needed)           # the delay slot
        self.assertNotIn(BASE + 8, p.needed)        # data behind the function


class DivideTest(unittest.TestCase):
    def test_same_register_twice(self):
        (p,) = pieces(words(0x3334, 0x3344, 0x000B, 0x0009))   # div1 r3,r3 ; div1 r4,r3 ; rts ; nop
        text = p.emit()
        self.assertIn('sat_div1_same(cpu, 3)', text)
        self.assertIn('sh_div1(cpu, 3, 4)', text)


class ChangedCodeTest(unittest.TestCase):
    """writes_sh2.py's programs: the function that is written over, and the loop that does it, are found."""

    def test_found(self):
        for way in writes_sh2.WAYS:
            image = S.read_program(writes_sh2.program(way))
            start = image.entries[0]
            found = {p.start: p for p in S.pieces(image, S.find(image))}
            self.assertEqual(sorted(found), [start, start + 4], way)
            self.assertEqual(found[start + 4].words, 8, way)
            self.assertIn(start + 4 + 6, found[start + 4].needed, way)          # the instruction the versions differ in
            self.assertGreater(len(found[start].order), 25, way)


class CompileTest(unittest.TestCase):
    def test_random_program_compiles(self):
        cxx = cxx_compiler.find_cxx()
        if not cxx:
            self.skipTest('no C++ compiler')
        with tempfile.TemporaryDirectory() as folder:
            image = S.read_program(random_sh2.program(3))
            texts = S.generate(image, S.find(image))
            for i, text in enumerate(texts):
                file = os.path.join(folder, f'{i}.cpp')
                with open(file, 'w', encoding='utf-8') as f:
                    f.write(text)
                r = subprocess.run([*cxx, '-std=c++20', '-fsyntax-only', '-w', '-I', os.path.join(S.ROOT, 'runtime'), file],
                                   capture_output=True, text=True)
                self.assertEqual(r.returncode, 0, r.stderr[:2000])


if __name__ == '__main__':
    unittest.main()
