# SPDX-License-Identifier: GPL-3.0-or-later
"""The Wii U's sound library (runtime/cafe/cemu/Cafe/OS/libs/snd_core) on the real threads, with
tools/cafe_test/sound_main.cpp: voices taken away while the game's callback runs, and two games in one process.

Run: python tools/tests/test_cafe_sound.py
"""
import glob
import os
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_cafe_game as game                           # noqa: E402

RUNTIME = os.path.join(game.ROOT, 'runtime')
CAFE = os.path.join(RUNTIME, 'cafe')


@unittest.skipUnless(game.CXX, 'no C++ compiler on PATH')
class SoundTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        folder = tempfile.TemporaryDirectory()
        cls.addClassCleanup(folder.cleanup)
        # the console's threads, compiled as for the other tests ...
        system, sound = os.path.join(folder.name, 'system'), os.path.join(folder.name, 'sound')
        os.mkdir(system)
        os.mkdir(sound)
        objects = game.compile_all(
            [*(f for f in game.system_sources() if os.path.basename(f) not in ('cafe_family.cpp', 'cafe_library.cpp')),
             *glob.glob(os.path.join(RUNTIME, 'cpu', 'interp', '*.cpp')),
             *(os.path.join(RUNTIME, 'platform', *name.split('/')) for name in
               (('win32/fiber.cpp', 'win32/stack_reserve.cpp') if game.WINDOWS else ('linux/fiber.cpp',)))], system)
        # ... and Cemu's sound library with its own names (in the order of cmake/cafe.cmake: the prelude needs the other two)
        names, cemu = os.path.join(CAFE, 'cemu_names'), os.path.join(CAFE, 'cemu')
        first = [part for name in ([] if game.WINDOWS else [os.path.join(RUNTIME, 'platform', 'compat.h')]) +
                 [os.path.join(RUNTIME, 'cpu', 'host_fma.h'), os.path.join(names, 'prelude.h')] for part in ('-include', name)]
        objects += game.compile_all(
            [os.path.join(game.ROOT, 'tools', 'cafe_test', 'sound_main.cpp'), os.path.join(CAFE, 'cafe_sound_libs.cpp'),
             *glob.glob(os.path.join(cemu, 'Cafe', 'OS', 'libs', 'snd_*', '*.cpp'))], sound,
            names, cemu, os.path.join(cemu, 'Cafe'), os.path.join(names, 'Cafe'), extra=first)
        cls.program = os.path.join(folder.name, 'test.exe')
        subprocess.run([*game.CXX, *game.SANITIZE, *([] if game.WINDOWS else ['-pthread']), '-o', cls.program, *objects], check=True)

    def play(self, scenario):
        # (the program itself says FROZEN when nothing moves for 30 s)
        done = subprocess.run([self.program, scenario], capture_output=True, text=True, timeout=600)
        self.assertEqual(done.returncode, 0, done.stdout[-3000:] + done.stderr[-3000:])

    def test_a_voice_is_taken_away_while_the_games_callback_runs(self):
        self.play('steal')

    def test_the_callback_gives_the_voice_back_itself(self):
        self.play('free')

    def test_several_threads_and_stranger_callbacks(self):
        for scenario in ('nested', 'other', 'storm', 'ends', 'quit', 'wild'):
            with self.subTest(scenario=scenario):
                self.play(scenario)

    def test_the_mixer(self):
        self.play('mixer')

    def test_a_second_game_is_heard_too(self):
        self.play('twice')


if __name__ == '__main__':
    unittest.main()
