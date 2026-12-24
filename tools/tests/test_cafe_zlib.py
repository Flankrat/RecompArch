# SPDX-License-Identifier: GPL-3.0-or-later
"""The Wii U's zlib125 (runtime/cafe/cafe_zlib.cpp), called as a game does by tools/cafe_test/zlib_main.cpp, against Python's zlib.

Needs zlib for C: the system's, or the one of a finished build: RECOMP_ZLIB=<its folder with include/ and lib/>. Skipped without.
Run: python tools/tests/test_cafe_zlib.py
"""
import glob
import os
import random
import subprocess
import sys
import tempfile
import unittest
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_cafe_game as game                           # noqa: E402

RUNTIME = os.path.join(game.ROOT, 'runtime')
HERE = os.environ.get('RECOMP_ZLIB')


def library():
    """(folders to include, what to link), or None: there is no zlib."""
    if HERE:
        found = [f for name in ('zs.lib', 'libz.a', 'libzs.a') for f in glob.glob(os.path.join(HERE, 'lib', name))]
        return ([os.path.join(HERE, 'include')], found[:1]) if found else None
    if not game.CXX:
        return None
    with tempfile.TemporaryDirectory() as folder:
        source = os.path.join(folder, 'try.cpp')
        with open(source, 'w', encoding='ascii') as f:
            f.write('#include <zlib.h>\nint main() { return !zlibVersion(); }\n')
        done = subprocess.run([*game.CXX, source, '-o', os.path.join(folder, 'try.exe'), '-lz'], capture_output=True)
        return ([], ['-lz']) if not done.returncode else None


ZLIB = library()


@unittest.skipUnless(game.CXX and ZLIB, 'no C++ compiler on PATH, or no zlib for it')
class ZlibTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        folder = tempfile.TemporaryDirectory()
        cls.addClassCleanup(folder.cleanup)
        cls.here = folder.name
        objects = game.compile_all(
            [*(f for f in game.system_sources() if os.path.basename(f) not in ('cafe_family.cpp', 'cafe_library.cpp')),
             os.path.join(RUNTIME, 'cafe', 'cafe_zlib.cpp'), os.path.join(game.ROOT, 'tools', 'cafe_test', 'zlib_main.cpp'),
             *glob.glob(os.path.join(RUNTIME, 'cpu', 'interp', '*.cpp')),
             *(os.path.join(RUNTIME, 'platform', *name.split('/')) for name in
               (('win32/fiber.cpp', 'win32/stack_reserve.cpp') if game.WINDOWS else ('linux/fiber.cpp',)))], cls.here, *ZLIB[0])
        cls.program = os.path.join(cls.here, 'test.exe')
        subprocess.run([*game.CXX, *game.SANITIZE, *([] if game.WINDOWS else ['-pthread']), '-o', cls.program, *objects, *ZLIB[1]], check=True)
        chance = random.Random(125)
        cls.plain = b''.join(bytes([chance.randrange(256)]) * chance.randrange(1, 40) for _ in range(12000))

    def run_it(self, mode, window, given, pieces=(1000, 777)):
        """(what it printed, by its first words; the bytes it made)"""
        there, made = os.path.join(self.here, 'in'), os.path.join(self.here, 'out')
        with open(there, 'wb') as f:
            f.write(given)
        done = subprocess.run([self.program, mode, str(window), *map(str, pieces), there, made], capture_output=True, text=True, timeout=300)
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
        self.assertNotIn('differ', done.stdout)
        said = dict(line.split(': ', 1) for line in done.stdout.splitlines() if ': ' in line)
        self.assertEqual(said['checksums'], f'{zlib.crc32(given):08x} {zlib.adler32(given):08x}')
        with open(made, 'rb') as f:
            return said, f.read()

    def test_unpacks_and_packs_as_python_does(self):
        for window in (15, 31, -15):                             # (zlib's own form, gzip's, none)
            for pieces in ((1000, 777), (1, 100000), (100000, 5000)):
                with self.subTest(window=window, pieces=pieces):
                    pack = zlib.compressobj(6, zlib.DEFLATED, window)
                    packed = pack.compress(self.plain) + pack.flush()
                    said, made = self.run_it('unpack', window, packed, pieces)
                    self.assertEqual(said['answer'], '1')        # (the stream's end)
                    self.assertTrue(made == self.plain, (len(made), len(self.plain)))
                    said, made = self.run_it('pack', window, self.plain[:60000], pieces)
                    self.assertEqual(said['answer'], '1')
                    self.assertTrue(zlib.decompress(made, window) == self.plain[:60000], len(made))

    def test_in_one_call(self):
        said, made = self.run_it('whole', 0, self.plain)
        self.assertEqual((said['answer'], said['too little room']), ('0', '-5'))
        self.assertTrue(made == self.plain)

    def test_damaged(self):
        packed = bytearray(zlib.compress(self.plain))
        packed[len(packed) // 2] ^= 0xFF
        packed[len(packed) // 2 + 1] ^= 0xFF
        self.assertEqual(self.run_it('damaged', 15, bytes(packed))[0]['answer'], '-3')
        self.assertEqual(self.run_it('damaged', 15, zlib.compress(self.plain)[:5000])[0]['answer'], '-5')      # (cut off)


if __name__ == '__main__':
    unittest.main()
