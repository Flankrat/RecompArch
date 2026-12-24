# SPDX-License-Identifier: GPL-3.0-or-later
"""Where a Wii U game's pictures lie in its memory: runtime/cafe/cafe_tiles.cpp with its own test program, and
cafe_surfaces.cpp, which the graphics files ask.

Run: python tools/tests/test_cafe_surfaces.py
"""
import os
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_cafe_game as game                           # noqa: E402

CAFE = os.path.join(game.ROOT, 'runtime', 'cafe')
TESTS = os.path.join(game.ROOT, 'tools', 'cafe_test')


@unittest.skipUnless(game.CXX, 'no C++ compiler on PATH')
class SurfacesTest(unittest.TestCase):
    def run_program(self, *sources):
        with tempfile.TemporaryDirectory() as here:
            objects = game.compile_all([*sources], here, os.path.join(game.ROOT, 'runtime'), CAFE)
            program = os.path.join(here, 'test.exe')
            subprocess.run([*game.CXX, *game.SANITIZE, *([] if game.WINDOWS else ['-pthread']), '-o', program, *objects], check=True)
            done = subprocess.run([program], capture_output=True, text=True, timeout=600)
            self.assertEqual(done.returncode, 0, done.stdout[-3000:] + done.stderr[-3000:])

    def test_tiles(self):
        self.run_program(os.path.join(TESTS, 'tiles_test.cpp'), os.path.join(CAFE, 'cafe_tiles.cpp'))

    def test_surfaces(self):
        self.run_program(os.path.join(TESTS, 'surfaces_main.cpp'), os.path.join(CAFE, 'cafe_surfaces.cpp'), os.path.join(CAFE, 'cafe_tiles.cpp'))


if __name__ == '__main__':
    unittest.main()
