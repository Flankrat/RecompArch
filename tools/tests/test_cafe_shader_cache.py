# SPDX-License-Identifier: GPL-3.0-or-later
"""The Wii U's shader cache on the PC (runtime/cafe/cafe_shader_cache.cpp), with tools/cafe_test/shader_cache_main.cpp.

Run: python tools/tests/test_cafe_shader_cache.py
"""
import os
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_cafe_game as game                           # noqa: E402

CAFE = os.path.join(game.ROOT, 'runtime', 'cafe')


@unittest.skipUnless(game.CXX, 'no C++ compiler on PATH')
class ShaderCacheTest(unittest.TestCase):
    def test_cache(self):
        with tempfile.TemporaryDirectory() as here:
            names = os.path.join(CAFE, 'cemu_names')
            # (in the order of cmake/cafe.cmake: the prelude includes what needs the other two)
            runtime = os.path.join(game.ROOT, 'runtime')
            first = [part for name in ([] if game.WINDOWS else [os.path.join(runtime, 'platform', 'compat.h')]) +
                     [os.path.join(runtime, 'cpu', 'host_fma.h'), os.path.join(names, 'prelude.h')] for part in ('-include', name)]
            objects = game.compile_all([os.path.join(game.ROOT, 'tools', 'cafe_test', 'shader_cache_main.cpp'),
                                        os.path.join(CAFE, 'cafe_shader_cache.cpp'),
                                        os.path.join(CAFE, 'cemu', 'util', 'helpers', 'Serializer.cpp')], here,
                                       names, os.path.join(CAFE, 'cemu'), extra=first)
            program = os.path.join(here, 'test.exe')
            subprocess.run([*game.CXX, *game.SANITIZE, *([] if game.WINDOWS else ['-pthread']), '-o', program, *objects], check=True)
            os.mkdir(os.path.join(here, 'cache'))
            done = subprocess.run([program, os.path.join(here, 'cache')], capture_output=True, text=True, timeout=60)
            self.assertEqual(done.returncode, 0, done.stdout + done.stderr)


if __name__ == '__main__':
    unittest.main()
